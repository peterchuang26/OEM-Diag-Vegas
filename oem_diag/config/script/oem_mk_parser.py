#!/usr/bin/env python3
"""
oem_mk_parser.py - Generate oem_cparser_tree.c and oem_cparser_tree.h from oem.cli

Usage:
    python3 oem_mk_parser.py <input.cli> [-o <output_dir>]

Generates:
    oem_cparser_tree.c  - Tree nodes + glue functions
    oem_cparser_tree.h  - Extern declarations + action function prototypes

Simplified version of vendor mk_parser.py, supporting:
    KEYWORD, STRING, UINT, UINT64, INT, HEX, HEX64, MACADDR, IPV4ADDR, PORT_LIST
"""

import re
import sys
import os
import itertools

# Configurable prefix for generated function names
# glue: cparser_glue_<path>, cmd: cparser_cmd_<path>
# Node names always use oem_node_ prefix
FUNC_PREFIX = ''

# Type mapping: cli type -> (C type, cparser getter suffix)
TYPE_MAP = {
    'STRING':     ('char *',            'string'),
    'UINT':       ('uint32_t ',         'uint'),
    'UINT64':     ('uint64_t ',         'uint64'),
    'INT':        ('int32_t ',          'int'),
    'INT64':      ('int64_t ',          'int64'),
    'HEX':        ('uint32_t ',         'hex'),
    'HEX64':      ('uint64_t ',         'hex64'),
    'FLOAT':      ('double ',           'float'),
    'MACADDR':    ('cparser_macaddr_t ', 'macaddr'),
    'IPV4ADDR':   ('uint32_t ',         'ipv4addr'),
    'PORT_LIST':  ('char *',            'string'),
}

# cparser node type enum names
NODE_TYPE_ENUM = {
    'ROOT':      'CPARSER_NODE_ROOT',
    'END':       'CPARSER_NODE_END',
    'KEYWORD':   'CPARSER_NODE_KEYWORD',
    'STRING':    'CPARSER_NODE_STRING',
    'UINT':      'CPARSER_NODE_UINT',
    'UINT64':    'CPARSER_NODE_UINT64',
    'INT':       'CPARSER_NODE_INT',
    'INT64':     'CPARSER_NODE_INT64',
    'HEX':       'CPARSER_NODE_HEX',
    'HEX64':     'CPARSER_NODE_HEX64',
    'FLOAT':     'CPARSER_NODE_FLOAT',
    'MACADDR':   'CPARSER_NODE_MACADDR',
    'IPV4ADDR':  'CPARSER_NODE_IPV4ADDR',
    'PORT_LIST': 'CPARSER_NODE_PORT_LIST',
}


class Token:
    """A parsed token from a CLI line."""
    def __init__(self, token_type, value, var_name=None, flags=None):
        self.type = token_type      # 'KEYWORD' or one of TYPE_MAP keys
        self.value = value          # keyword string or variable name
        self.var_name = var_name    # for params: the variable name
        self.flags = flags or []    # cparser flags list

    def is_param(self):
        return self.type != 'KEYWORD'

    def path_name(self):
        """Name used in the node path."""
        if self.is_param():
            return self.var_name
        return self.value.replace('-', '_')


class TreeNode:
    """A node in the parse tree."""
    def __init__(self, token_type, param_str, desc=None, flags=None):
        self.type = token_type          # 'KEYWORD', 'STRING', 'UINT', etc.
        self.param_str = param_str      # display string: keyword or "<TYPE:name>"
        self.desc = desc
        self.flags = flags or []        # cparser flags list
        self.children = []              # ordered list of children
        self.parent = None
        self.path = ''                  # path from root for naming

    def find_child(self, token_type, param_str):
        """Find existing child matching type and param."""
        for c in self.children:
            if c.type == token_type and c.param_str == param_str:
                return c
        return None

    def add_child(self, child):
        """Add child node, return existing if duplicate. Merge flags if duplicate found."""
        existing = self.find_child(child.type, child.param_str)
        if existing:
            # Merge flags: combine with existing flags
            if child.flags:
                if existing.flags:
                    # Merge both lists, remove duplicates
                    existing.flags = list(set(existing.flags + child.flags))
                else:
                    existing.flags = child.flags[:]
            return existing
        child.parent = self
        self.children.append(child)
        return child

    def is_param(self):
        return self.type not in ('ROOT', 'END', 'KEYWORD')


def process_def_file(filename, labels, search_dirs=None):
    """
    Read a config header file (e.g. autoconf.h or cmd_flag.h) and extract
    #define/#undef. Supports #include, #ifdef/#ifndef/#endif within the file.

    search_dirs: list of directories to search for #include files.
    """
    if search_dirs is None:
        search_dirs = []

    if not os.path.exists(filename):
        print(f'Error: config file {filename} not found', file=sys.stderr)
        sys.exit(1)

    disable_stack = []
    num_disable = 0

    with open(filename, 'r') as f:
        for line in f:
            line = line.strip()

            # #endif
            if re.match(r'^#endif', line):
                if disable_stack:
                    _, was_disabled = disable_stack.pop()
                    if was_disabled:
                        num_disable -= 1
                continue

            # #ifdef SYMBOL
            m = re.match(r'^#ifdef\s+(\S+)', line)
            if m:
                symbol = m.group(1)
                is_disabled = not (symbol in labels and labels[symbol])
                disable_stack.append((symbol, is_disabled))
                if is_disabled:
                    num_disable += 1
                continue

            # #ifndef SYMBOL
            m = re.match(r'^#ifndef\s+(\S+)', line)
            if m:
                symbol = m.group(1)
                is_disabled = (symbol in labels and labels[symbol])
                disable_stack.append((symbol, is_disabled))
                if is_disabled:
                    num_disable += 1
                continue

            # Skip lines inside disabled block
            if num_disable > 0:
                continue

            # #include "file.h"
            m = re.match(r'^#include\s+"(.+)"', line)
            if m:
                inc_name = m.group(1)
                # Search in: same directory as current file, then search_dirs
                inc_path = None
                candidates = [os.path.join(os.path.dirname(filename), inc_name)]
                candidates += [os.path.join(d, inc_name) for d in search_dirs]
                for c in candidates:
                    if os.path.exists(c):
                        inc_path = c
                        break
                if inc_path:
                    process_def_file(inc_path, labels, search_dirs)
                continue

            # #define SYMBOL
            m = re.match(r'^#define\s+(\S+)', line)
            if m:
                labels[m.group(1)] = 1
                continue

            # #undef SYMBOL
            m = re.match(r'^#undef\s+(\S+)', line)
            if m:
                labels[m.group(1)] = 0


def parse_cli_file(filename, labels=None):
    """
    Parse a .cli file and return list of (tokens, descriptions) tuples.

    Format:
        //description for token1
        //description for token2
        keyword1 <TYPE:var>

    Supports preprocessor directives:
        #ifdef SYMBOL
        #ifndef SYMBOL
        #endif
        #include "other.cli"

    labels: dict of defined symbols for conditional compilation.
    """
    if labels is None:
        labels = {}

    commands = []
    comments = []
    disable_stack = []  # stack of (symbol, is_disabled) tuples
    num_disable = 0

    if not os.path.exists(filename):
        print(f'Error: {filename} not found', file=sys.stderr)
        sys.exit(1)

    with open(filename, 'r') as f:
        line_num = 0
        for line in f:
            line_num += 1
            line = line.rstrip('\n')

            # #endif
            m = re.match(r'^#endif', line)
            if m:
                if not disable_stack:
                    print(f'{filename}:{line_num}: unmatched #endif', file=sys.stderr)
                    sys.exit(1)
                _, was_disabled = disable_stack.pop()
                if was_disabled:
                    num_disable -= 1
                continue

            # #ifdef SYMBOL
            m = re.match(r'^#ifdef\s+(\S+)', line)
            if m:
                symbol = m.group(1)
                is_disabled = not (symbol in labels and labels[symbol])
                disable_stack.append((symbol, is_disabled))
                if is_disabled:
                    num_disable += 1
                continue

            # #ifndef SYMBOL
            m = re.match(r'^#ifndef\s+(\S+)', line)
            if m:
                symbol = m.group(1)
                is_disabled = (symbol in labels and labels[symbol])
                disable_stack.append((symbol, is_disabled))
                if is_disabled:
                    num_disable += 1
                continue

            # Skip lines inside disabled block
            if num_disable > 0:
                continue

            # #include "file.cli"
            m = re.match(r'^#include\s+"(.+)"', line)
            if m:
                inc_path = m.group(1)
                # Resolve relative to current file's directory
                base_dir = os.path.dirname(filename)
                inc_full = os.path.join(base_dir, inc_path)
                sub_commands = parse_cli_file(inc_full, labels)
                commands.extend(sub_commands)
                continue

            # Skip blank lines (reset comments)
            if line.strip() == '':
                comments = []
                continue

            # Comment line
            m = re.match(r'^\s*//\s*(.*)', line)
            if m:
                comments.append(m.group(1))
                continue

            # Command line
            tokens = parse_command_line(line.strip())
            if tokens:
                commands.append((tokens, comments))
            comments = []

    if disable_stack:
        print(f'{filename}: {len(disable_stack)} unmatched #ifdef/#ifndef', file=sys.stderr)
        sys.exit(1)

    return commands


def parse_command_line(line):
    """
    Parse a command line into Token objects.
    Supports selection syntax: ( X | Y | Z )
    Supports optional syntax: { X | Y }
    """
    tokens = []
    flags = []
    num_opt_start = 0
    num_opt_end = 0
    num_sel_start = 0
    num_sel_end = 0
    
    parts = re.split(r'\s+', line)
    for p in parts:
        if not p:
            continue
        
        # Handle selection start: (
        if p == '(':
            flags = ['CPARSER_NODE_FLAGS_SEL_START']
            num_sel_start += 1
            continue
        
        # Handle selection separator: |
        if p == '|':
            if num_opt_start > num_opt_end:
                flags = ['CPARSER_NODE_FLAGS_OPT_PARTIAL']
            elif num_sel_start > num_sel_end:
                flags = ['CPARSER_NODE_FLAGS_SEL_PARTIAL']
            continue
        
        # Handle selection end: )
        if p == ')':
            flags = ['CPARSER_NODE_FLAGS_SEL_END']
            num_sel_end += 1
            # Mark last token with SEL_END
            if tokens:
                tokens[-1].flags = ['CPARSER_NODE_FLAGS_SEL_END']
            continue
        
        # Handle optional start: {
        if p == '{':
            flags = ['CPARSER_NODE_FLAGS_OPT_START']
            num_opt_start += 1
            num_sel_start += 1
            continue
        
        # Handle optional end: }
        if p == '}':
            flags = ['CPARSER_NODE_FLAGS_OPT_END']
            num_opt_end += 1
            num_sel_end += 1
            if tokens and 'CPARSER_NODE_FLAGS_OPT_START' not in tokens[-1].flags:
                tokens[-1].flags = flags
            continue
        
        # Set current flags based on nesting state
        if num_opt_start > num_opt_end:
            pass  # flags already set
        elif num_sel_start > num_sel_end:
            pass  # flags already set
        else:
            flags = []
        
        # Check for parameter: <TYPE:name>
        m = re.match(r'^<(\w+):(\w+)>$', p)
        if m:
            ptype = m.group(1)
            pname = m.group(2)
            if ptype not in TYPE_MAP:
                print(f'Warning: unknown type {ptype}, skipping', file=sys.stderr)
                continue
            tokens.append(Token(ptype, f'<{ptype}:{pname}>', pname, flags[:]))
        else:
            # Keyword - validate
            if not re.match(r'^[a-zA-Z0-9_-]+$', p):
                print(f'Warning: invalid keyword "{p}", skipping', file=sys.stderr)
                continue
            tokens.append(Token('KEYWORD', p, None, flags[:]))
    
    return tokens


def expand_selection_paths(tokens, descs):
    """
    Expand selection groups ( A | B | C ) into multiple paths.

    Each path takes one alternative from each selection group.
    Non-selection commands return a single-element list.

    This mirrors the vendor mk_parser.py 'sel_times' loop logic:
    each alternative path is inserted into the tree separately,
    and add_child() de-duplicates shared prefix/suffix nodes so that
    the alternatives appear as SIBLINGS (not children) in the tree.

    Example:
        port ( <PORT_LIST:ports> | all ) on  -->  2 paths:
          [port, PORT_LIST, on]   (SEL_START on PORT_LIST)
          [port, all, on]         (SEL_END   on all)
    """
    # Tag each token: (group_idx, alt_idx) if inside a selection, else None
    token_group = [None] * len(tokens)
    groups_count = []   # number of alternatives per group
    group_idx = -1
    alt_idx = 0
    in_group = False

    for i, tok in enumerate(tokens):
        flags = tok.flags
        if 'CPARSER_NODE_FLAGS_SEL_START' in flags:
            group_idx += 1
            alt_idx = 0
            in_group = True
            groups_count.append(1)
            token_group[i] = (group_idx, alt_idx)
        elif 'CPARSER_NODE_FLAGS_SEL_PARTIAL' in flags and in_group:
            alt_idx += 1
            groups_count[group_idx] += 1
            token_group[i] = (group_idx, alt_idx)
        elif 'CPARSER_NODE_FLAGS_SEL_END' in flags and in_group:
            alt_idx += 1
            groups_count[group_idx] += 1
            token_group[i] = (group_idx, alt_idx)
            in_group = False
            alt_idx = 0

    if not groups_count:
        # No selection groups -- return single path unchanged
        return [(tokens, descs)]

    # Enumerate all combinations: one alternative per group
    combinations = list(itertools.product(*[range(n) for n in groups_count]))

    paths = []
    for selections in combinations:
        path_tokens = []
        path_descs  = []
        for i, tok in enumerate(tokens):
            tg   = token_group[i]
            desc = descs[i] if i < len(descs) else None
            if tg is None:
                path_tokens.append(tok)
                path_descs.append(desc)
            else:
                grp, alt = tg
                if selections[grp] == alt:
                    path_tokens.append(tok)
                    path_descs.append(desc)
                # else: this token belongs to a different alternative -- skip
        paths.append((path_tokens, path_descs))

    return paths


def build_tree(commands):
    """
    Build a parse tree from all commands, expanding selection groups.

    Each (tokens, descs) entry also carries the *original* (un-expanded)
    token list so that generate_glue_function / generate_action_prototype
    can derive the vendor-style merged cmd name.
    """
    root = TreeNode('ROOT', '')
    root.path = ''

    # end_node_originals: map glue_name -> original tokens
    # Used later when generating glue functions and prototypes.
    root._end_originals = {}

    for tokens, descs in commands:
        # Expand ( A | B ) into individual paths; non-selection commands
        # return a single-element list so the loop below is always correct.
        for path_tokens, path_descs in expand_selection_paths(tokens, descs):
            cur = root
            for i, tok in enumerate(path_tokens):
                if tok.is_param():
                    param_str = tok.value
                else:
                    param_str = tok.value

                desc = path_descs[i] if i < len(path_descs) else None

                child = TreeNode(tok.type, param_str, desc, tok.flags)
                if tok.is_param():
                    child.path = cur.path + '_' + tok.var_name
                else:
                    child.path = cur.path + '_' + tok.value.replace('-', '_')

                child = cur.add_child(child)
                if desc and not child.desc:
                    child.desc = desc
                if tok.flags and not child.flags:
                    child.flags = tok.flags
                cur = child

            # Add END node for this expanded path
            if FUNC_PREFIX:
                glue_name = f'cparser_glue_{FUNC_PREFIX}' + cur.path
            else:
                glue_name = 'cparser_glue' + cur.path
            end_node = TreeNode('END', glue_name)
            end_node.path = cur.path + '_eol'
            end_desc = path_descs[0] if path_descs else None
            end_node.desc = end_desc
            added = cur.add_child(end_node)

            # Record original tokens for this glue name (first writer wins;
            # all expanded paths from the same .cli line share the same
            # original tokens, so any one of them is correct).
            if glue_name not in root._end_originals:
                root._end_originals[glue_name] = tokens

    return root


def collect_nodes_postorder(node, result=None):
    """Collect all nodes in post-order (children first, then self)."""
    if result is None:
        result = []
    for child in reversed(node.children):
        collect_nodes_postorder(child, result)
    if node.type != 'ROOT':
        result.append(node)
    return result


def collect_end_nodes(node, result=None):
    """Collect all END nodes."""
    if result is None:
        result = []
    if node.type == 'END':
        result.append(node)
    for child in node.children:
        collect_end_nodes(child, result)
    return result


def get_path_from_root(end_node):
    """Get list of nodes from root to this end_node (excluding ROOT and END)."""
    path = []
    cur = end_node.parent
    while cur and cur.type != 'ROOT':
        path.insert(0, cur)
        cur = cur.parent
    return path


def node_c_name(node):
    """Generate C variable name for a node."""
    if node.type == 'END':
        return f'oem_node{node.path}'
    elif node.is_param():
        return f'oem_node{node.path}_TN'
    else:
        return f'oem_node{node.path}'


def get_selection_groups(tokens):
    """
    Analyse a token list and return a list of selection groups.
    Each group is a dict:
      {
        'token_idx': int,          # index in tokens[] of the first alternative
        'alternatives': [Token, ...]  # all alternatives in this group
      }
    Tokens that are NOT inside a selection group have group_idx == None.
    Also returns a parallel list token_group[i] = group_index or None.
    """
    groups = []          # list of {'token_idx': int, 'alternatives': [...]}
    token_group = [None] * len(tokens)  # group index for each token, or None
    cur_group = None

    for i, tok in enumerate(tokens):
        flags = tok.flags
        if 'CPARSER_NODE_FLAGS_SEL_START' in flags:
            cur_group = {'first_token_idx': i, 'alternatives': [tok]}
            groups.append(cur_group)
            token_group[i] = len(groups) - 1
        elif ('CPARSER_NODE_FLAGS_SEL_PARTIAL' in flags or
              'CPARSER_NODE_FLAGS_SEL_END' in flags) and cur_group is not None:
            cur_group['alternatives'].append(tok)
            token_group[i] = len(groups) - 1
            if 'CPARSER_NODE_FLAGS_SEL_END' in flags:
                cur_group = None

    return groups, token_group


def _canonical_cmd_name(original_tokens):
    """
    Build the *merged* cparser_cmd_* name for original (un-expanded) tokens.

    Selection groups ( A | B ) contribute ALL alternatives joined by '_'.
    e.g. ( <PORT_LIST:ports> | all ) → 'ports_all'
         ( G | Y )                   → 'G_Y'
    """
    groups, token_group = get_selection_groups(original_tokens)

    parts = []
    seen_groups = set()
    for i, tok in enumerate(original_tokens):
        g = token_group[i]
        if g is None:
            # Normal token
            if tok.is_param():
                parts.append(tok.var_name)
            else:
                parts.append(tok.value.replace('-', '_'))
        else:
            if g not in seen_groups:
                seen_groups.add(g)
                alts = groups[g]['alternatives']
                alt_names = []
                for a in alts:
                    if a.is_param():
                        alt_names.append(a.var_name)
                    else:
                        alt_names.append(a.value.replace('-', '_'))
                parts.append('_'.join(alt_names))
    return 'cparser_cmd_' + '_'.join(parts)


def generate_glue_function(end_node, original_tokens=None):
    """
    Generate a vendor-style glue function for an END node.

    When original_tokens is supplied (the raw un-expanded token list from the
    .cli line), the glue function uses TOKEN_CHAR / TOKEN_STR runtime checks
    to distinguish selection alternatives — exactly like the vendor diag code.
    The action function called has a *merged* name that encodes all alternatives.

    When original_tokens is None (legacy), the old per-path behaviour is used.
    """
    path = get_path_from_root(end_node)
    glue_name = end_node.param_str

    # ----------------------------------------------------------------
    # Determine the action function name
    # ----------------------------------------------------------------
    if original_tokens is not None:
        cmd_name = _canonical_cmd_name(original_tokens)
    else:
        cmd_name = glue_name.replace('cparser_glue_', 'cparser_cmd_')

    lines = []
    lines.append(f'static cparser_result_t')
    lines.append(f'{glue_name}(cparser_t *parser)')
    lines.append('{')

    # ----------------------------------------------------------------
    # Collect PARAM nodes from the expanded path (for cparser_get_* calls)
    # These are the params actually present in THIS expanded path.
    # ----------------------------------------------------------------
    path_params = [(i, n) for i, n in enumerate(path) if n.is_param()]

    # ----------------------------------------------------------------
    # Collect ALL params required by the canonical action function
    # (derived from original_tokens, which may include params not present
    #  in this expanded path, e.g. 'ports' is absent in the 'all' path).
    # ----------------------------------------------------------------
    if original_tokens is not None:
        # Build ordered list of unique param tokens from original tokens
        all_cmd_params = []  # list of Token
        seen_vars_orig = set()
        for tok in original_tokens:
            if tok.is_param():
                if tok.var_name not in seen_vars_orig:
                    seen_vars_orig.add(tok.var_name)
                    all_cmd_params.append(tok)
    else:
        all_cmd_params = None  # use path_params only

    # Declare and extract variables for params present in this path
    if path_params:
        need_rc = False
        for idx, p in path_params:
            c_type = TYPE_MAP[p.type][0]
            var_name = p.param_str.split(':')[1].rstrip('>')
            if p.type in ('STRING', 'PORT_LIST'):
                lines.append(f'    {c_type}{var_name}_ptr = NULL;')
            else:
                lines.append(f'    {c_type}{var_name}_val;')
                lines.append(f'    {c_type}*{var_name}_ptr = NULL;')
                need_rc = True

        # Also declare NULL placeholders for params required by cmd but
        # absent in this expanded path (e.g. 'ports' in the 'all' path)
        if all_cmd_params is not None:
            path_var_names = {p.param_str.split(':')[1].rstrip('>') for _, p in path_params}
            for tok in all_cmd_params:
                if tok.var_name not in path_var_names:
                    c_type = TYPE_MAP[tok.type][0]
                    if tok.type in ('STRING', 'PORT_LIST'):
                        lines.append(f'    {c_type}{tok.var_name}_ptr = NULL;')
                    else:
                        lines.append(f'    {c_type}{tok.var_name}_val;')
                        lines.append(f'    {c_type}*{tok.var_name}_ptr = NULL;')
                        need_rc = True

        if need_rc or any(p.type not in ('STRING', 'PORT_LIST') for _, p in path_params):
            lines.append('    cparser_result_t rc;')
        else:
            lines.append('    cparser_result_t rc;')
        lines.append('')

        for idx, p in path_params:
            var_name = p.param_str.split(':')[1].rstrip('>')
            getter = TYPE_MAP[p.type][1]
            token_idx = idx
            if p.type in ('STRING', 'PORT_LIST'):
                lines.append(f'    if ({token_idx + 1} <= parser->cmd_tokens) {{')
                lines.append(f'        rc = cparser_get_{getter}(&parser->tokens[{token_idx}], &{var_name}_ptr);')
                lines.append(f'        if (CPARSER_OK != rc) return rc;')
                lines.append(f'    }}')
            else:
                lines.append(f'    if ({token_idx + 1} <= parser->cmd_tokens) {{')
                lines.append(f'        rc = cparser_get_{getter}(&parser->tokens[{token_idx}], &{var_name}_val);')
                lines.append(f'        if (CPARSER_OK != rc) return rc;')
                lines.append(f'        {var_name}_ptr = &{var_name}_val;')
                lines.append(f'    }}')
    else:
        # No params in this expanded path, but canonical cmd may still need them
        if all_cmd_params:
            lines.append('    cparser_result_t rc;')
            lines.append('    (void)rc;')
            for tok in all_cmd_params:
                c_type = TYPE_MAP[tok.type][0]
                if tok.type in ('STRING', 'PORT_LIST'):
                    lines.append(f'    {c_type}{tok.var_name}_ptr = NULL;')
                else:
                    lines.append(f'    {c_type}{tok.var_name}_val;')
                    lines.append(f'    {c_type}*{tok.var_name}_ptr = NULL;')
            lines.append('')

    # ----------------------------------------------------------------
    # Build argument list for the action function call
    # Use all_cmd_params order if available (matches prototype order)
    # ----------------------------------------------------------------
    args = ['&parser->context']
    if all_cmd_params is not None:
        for tok in all_cmd_params:
            if tok.type in ('STRING', 'PORT_LIST'):
                args.append(f'&{tok.var_name}_ptr')
            else:
                args.append(f'{tok.var_name}_ptr')
    else:
        seen_vars = set()
        for idx, p in path_params:
            var_name = p.param_str.split(':')[1].rstrip('>')
            if var_name in seen_vars:
                continue
            seen_vars.add(var_name)
            if p.type in ('STRING', 'PORT_LIST'):
                args.append(f'&{var_name}_ptr')
            else:
                args.append(f'{var_name}_ptr')

    if len(args) == 1:
        lines.append(f'    return {cmd_name}({args[0]});')
    else:
        lines.append(f'    return {cmd_name}({args[0]},')
        for i, a in enumerate(args[1:]):
            if i < len(args) - 2:
                lines.append(f'        {a},')
            else:
                lines.append(f'        {a});')

    lines.append('}')
    lines.append('')
    return '\n'.join(lines)


def generate_node_struct(node, all_nodes_postorder):
    """Generate C struct for a single node."""
    c_name = node_c_name(node)
    node_type_enum = NODE_TYPE_ENUM.get(node.type, f'CPARSER_NODE_{node.type}')

    # Determine param field
    if node.type == 'END':
        param_field = f'(void *){node.param_str}'
    elif node.type == 'KEYWORD':
        param_field = f'(void *)"{node.param_str}"'
    else:
        # Parameter node: "<TYPE:name>"
        param_field = f'(void *)"{node.param_str}"'

    # Determine desc
    if node.desc:
        desc_field = f'"{node.desc}"'
    else:
        desc_field = 'NULL'

    # Determine flags
    if node.flags:
        flags_field = ' | '.join(node.flags)
    else:
        flags_field = '0'

    # Determine sibling (next sibling in parent's children list)
    sibling_field = 'NULL'
    if node.parent:
        siblings = node.parent.children
        idx = siblings.index(node)
        if idx + 1 < len(siblings):
            sibling_field = f'&{node_c_name(siblings[idx + 1])}'

    # Determine children (first child)
    children_field = 'NULL'
    if node.children:
        children_field = f'&{node_c_name(node.children[0])}'

    # Determine if static or extern
    # Top-level commands (direct children of ROOT) are extern, rest are static
    is_toplevel = (node.parent and node.parent.type == 'ROOT')
    storage = '' if is_toplevel else 'static '

    lines = []
    lines.append(f'{storage}cparser_node_t {c_name} = {{')
    lines.append(f'    {node_type_enum},')
    lines.append(f'    {flags_field},')
    lines.append(f'    {param_field},')
    lines.append(f'    {desc_field},')
    lines.append(f'    {sibling_field},')
    lines.append(f'    {children_field}')
    lines.append(f'}};')
    return '\n'.join(lines)


def generate_action_prototype(end_node, original_tokens=None):
    """
    Generate action function prototype for .h file.

    When original_tokens is given, uses the merged (vendor-style) cmd name
    and collects params from the *original* token list (not the expanded path),
    so that PORT_LIST and keyword-alternative selection groups are represented
    by a single pointer parameter (PORT_LIST → char **port_ptr).
    """
    path = get_path_from_root(end_node)

    if original_tokens is not None:
        cmd_name = _canonical_cmd_name(original_tokens)
        # Build params from original tokens: only PARAM tokens contribute
        params = ['cparser_context_t *context']
        seen_vars = set()
        for tok in original_tokens:
            if tok.is_param():
                var_name = tok.var_name
                if var_name in seen_vars:
                    continue
                seen_vars.add(var_name)
                c_type = TYPE_MAP[tok.type][0]
                if tok.type in ('STRING', 'PORT_LIST'):
                    params.append(f'char **{var_name}_ptr')
                else:
                    params.append(f'{c_type}*{var_name}_ptr')
    else:
        cmd_name = end_node.param_str.replace('cparser_glue_', 'cparser_cmd_')
        params = ['cparser_context_t *context']
        for n in path:
            if n.is_param():
                var_name = n.param_str.split(':')[1].rstrip('>')
                c_type = TYPE_MAP[n.type][0]
                if n.type in ('STRING', 'PORT_LIST'):
                    params.append(f'char **{var_name}_ptr')
                else:
                    params.append(f'{c_type}*{var_name}_ptr')

    param_str = ',\n    '.join(params)
    return f'cparser_result_t {cmd_name}(\n    {param_str});'


def generate_c_file(root):
    """Generate the complete .c file content."""
    lines = []

    # Header
    lines.append('/*----------------------------------------------------------------------')
    lines.append(' * This file is generated by oem_mk_parser.py.')
    lines.append(' * DO NOT EDIT MANUALLY.')
    lines.append(' *----------------------------------------------------------------------*/')
    lines.append('#include <stdint.h>')
    lines.append('#include <stdio.h>')
    lines.append('#include <parser/cparser.h>')
    lines.append('#include <parser/cparser_priv.h>')
    lines.append('#include <parser/cparser_token.h>')
    lines.append('#include <parser/oem_cparser_tree.h>')
    lines.append('')

    # Glue functions
    lines.append('/*')
    lines.append(' * Glue functions')
    lines.append(' */')
    end_originals = getattr(root, '_end_originals', {})
    end_nodes = collect_end_nodes(root)
    for en in end_nodes:
        orig = end_originals.get(en.param_str)
        lines.append(generate_glue_function(en, original_tokens=orig))

    # Forward declarations for all nodes (to avoid ordering issues)
    lines.append('/*')
    lines.append(' * Forward declarations')
    lines.append(' */')
    all_nodes = collect_nodes_postorder(root)
    for node in all_nodes:
        c_name = node_c_name(node)
        is_toplevel = (node.parent and node.parent.type == 'ROOT')
        storage = 'extern' if is_toplevel else 'static'
        lines.append(f'{storage} cparser_node_t {c_name};')
    lines.append('')

    # Node structs (post-order)
    lines.append('/*')
    lines.append(' * Parse tree nodes (post-order)')
    lines.append(' */')
    for node in all_nodes:
        lines.append(generate_node_struct(node, all_nodes))
        lines.append('')

    return '\n'.join(lines)


def generate_h_file(root):
    """Generate the complete .h file content."""
    lines = []

    lines.append('/*----------------------------------------------------------------------')
    lines.append(' * This file is generated by oem_mk_parser.py.')
    lines.append(' * DO NOT EDIT MANUALLY.')
    lines.append(' *----------------------------------------------------------------------*/')
    lines.append('#ifndef __OEM_CPARSER_TREE_H__')
    lines.append('#define __OEM_CPARSER_TREE_H__')
    lines.append('')
    lines.append('#include <parser/cparser.h>')
    lines.append('#include <parser/cparser_priv.h>')
    lines.append('')

    # Extern declarations for top-level command nodes
    lines.append('/*')
    lines.append(' * OEM command tree root nodes (top-level commands)')
    lines.append(' */')
    if root.children:
        for child in root.children:
            c_name = node_c_name(child)
            lines.append(f'extern cparser_node_t {c_name};')
    lines.append('')

    # Action function prototypes
    # De-duplicate: multiple glue functions (expanded paths) may map to the
    # same merged cparser_cmd_* name — emit each prototype only once.
    lines.append('/*')
    lines.append(' * OEM action function prototypes')
    lines.append(' */')
    end_originals = getattr(root, '_end_originals', {})
    end_nodes = collect_end_nodes(root)
    seen_protos = set()
    for en in end_nodes:
        orig = end_originals.get(en.param_str)
        proto = generate_action_prototype(en, original_tokens=orig)
        if proto not in seen_protos:
            seen_protos.add(proto)
            lines.append(proto)
            lines.append('')

    # Init function
    lines.append('/*')
    lines.append(' * OEM init function - attach OEM nodes to cparser_root')
    lines.append(' */')
    lines.append('void oem_diag_init(cparser_node_t *root);')
    lines.append('')
    lines.append('#endif /* __OEM_CPARSER_TREE_H__ */')
    lines.append('')

    return '\n'.join(lines)


def main():
    usage = f"""Usage: {sys.argv[0]} <input.cli> [options]

Options:
    -o <dir>        Output directory for .c file (default: .)
    -i <dir>        Output directory for .h file (default: same as -o)
    -D <SYMBOL>     Define a symbol for conditional compilation
    -DF <file>      Read defines from a config header (e.g. autoconf.h)
    -fd <dir>       Flag file search directory (can be specified multiple times)
    -f <file>       Read defines from a flag header (resolved via -fd dirs)
"""
    if len(sys.argv) < 2:
        print(usage, file=sys.stderr)
        sys.exit(1)

    cli_file = sys.argv[1]
    out_dir = '.'
    h_out_dir = None  # if None, use out_dir
    labels = {}
    flag_dirs = []    # directories for resolving -f flag files
    flag_files = []   # flag files to process (after all -DF are loaded)

    # Parse arguments
    i = 2
    while i < len(sys.argv):
        if sys.argv[i] == '-o' and i + 1 < len(sys.argv):
            out_dir = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == '-i' and i + 1 < len(sys.argv):
            h_out_dir = sys.argv[i + 1]
            i += 2
        elif sys.argv[i] == '-D' and i + 1 < len(sys.argv):
            labels[sys.argv[i + 1]] = 1
            i += 2
        elif sys.argv[i] == '-DF' and i + 1 < len(sys.argv):
            process_def_file(sys.argv[i + 1], labels)
            i += 2
        elif sys.argv[i] == '-fd' and i + 1 < len(sys.argv):
            flag_dirs.append(sys.argv[i + 1])
            i += 2
        elif sys.argv[i] == '-f' and i + 1 < len(sys.argv):
            flag_files.append(sys.argv[i + 1])
            i += 2
        else:
            i += 1

    # Process flag files (after -DF so Kconfig symbols are available)
    for ff in flag_files:
        resolved = None
        for fd in flag_dirs:
            candidate = os.path.join(fd, ff)
            if os.path.exists(candidate):
                resolved = candidate
                break
        if resolved is None and os.path.exists(ff):
            resolved = ff
        if resolved is None:
            print(f'Error: flag file {ff} not found in dirs: {flag_dirs}', file=sys.stderr)
            sys.exit(1)
        process_def_file(resolved, labels, flag_dirs)

    if h_out_dir is None:
        h_out_dir = out_dir

    if not os.path.exists(cli_file):
        print(f'Error: {cli_file} not found', file=sys.stderr)
        sys.exit(1)

    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(h_out_dir, exist_ok=True)

    if labels:
        print(f'Defines: {" ".join(labels.keys())}')

    # Parse .cli
    commands = parse_cli_file(cli_file, labels)
    print(f'Parsed {len(commands)} commands from {cli_file}')

    # Build tree
    root = build_tree(commands)

    # Generate files
    c_content = generate_c_file(root)
    h_content = generate_h_file(root)

    c_path = os.path.join(out_dir, 'oem_cparser_tree.c')
    h_path = os.path.join(h_out_dir, 'oem_cparser_tree.h')

    with open(c_path, 'w') as f:
        f.write(c_content)
    print(f'Generated: {c_path}')

    with open(h_path, 'w') as f:
        f.write(h_content)
    print(f'Generated: {h_path}')

    # Summary
    all_nodes = collect_nodes_postorder(root)
    end_nodes = collect_end_nodes(root)
    print(f'{len(end_nodes)} commands, {len(all_nodes)} tree nodes.')


if __name__ == '__main__':
    main()
