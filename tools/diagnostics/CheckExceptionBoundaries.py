#!/usr/bin/env python3
"""Clang AST check for exception escapes in selected recovery/cleanup code.

This is a scoped gate, not a whole-program exception proof. Indirect/member
calls whose declaration Clang omits are emitted as unresolved review items.
"""
import argparse
import collections
import json
import re
from pathlib import Path
import shlex
import subprocess
import sys


def documents(text):
    decoder = json.JSONDecoder()
    while text.strip():
        text = text.lstrip()
        value, end = decoder.raw_decode(text)
        yield value
        text = text[end:]


def inspect(roots):
    findings, unresolved = [], []
    functions = []
    def collect(node):
        if node.get('kind') in ('FunctionDecl', 'CXXMethodDecl', 'CXXConstructorDecl', 'CXXDestructorDecl'):
            if any(c.get('kind') in ('CompoundStmt', 'CXXTryStmt') for c in node.get('inner', [])):
                functions.append(node)
        for child in node.get('inner', []):
            collect(child)
    for root in roots:
        collect(root)

    def report(target, owner, node, reason):
        begin = node.get('range', {}).get('begin', node.get('loc', {}))
        target.append({'function': owner.get('name'), 'offset': begin.get('offset'),
                       'line': begin.get('line'), 'kind': node.get('kind'), 'reason': reason})

    def nothrow(signature):
        return 'noexcept' in signature and not re.search(r'noexcept\s*\(\s*false\s*\)', signature)

    for owner in functions:
        noescape = nothrow(owner.get('type', {}).get('qualType', ''))
        def visit(node, protected=False, in_catch=False):
            kind = node.get('kind')
            children = node.get('inner', [])
            # Nested callable bodies are checked as separate functions. Their
            # capture initializers still execute in the enclosing function.
            if kind in ('CXXRecordDecl', 'CXXMethodDecl', 'FunctionDecl'):
                return
            if kind == 'CXXTryStmt':
                catches = children[1:]
                catches_all = any(c.get('kind') == 'CXXCatchStmt' and
                                  not any(v.get('kind') == 'VarDecl' for v in c.get('inner', []))
                                  for c in catches)
                if children:
                    visit(children[0], protected or catches_all, in_catch)
                for catch in catches:
                    visit(catch, protected, True)
                return
            if kind == 'LambdaExpr':
                for child in children:
                    if child.get('kind') not in ('CXXRecordDecl', 'CompoundStmt'):
                        visit(child, protected, in_catch)
                return
            enforce = noescape and not protected
            if kind in ('CXXThrowExpr', 'CXXNewExpr') and (enforce or (in_catch and kind == 'CXXNewExpr')):
                report(findings, owner, node, 'exception-capable operation escapes noexcept' if enforce else 'allocation in error handler')
            if kind in ('CXXConstructExpr', 'CXXTemporaryObjectExpr'):
                signature = node.get('ctorType', {}).get('qualType', '')
                value_type = node.get('type', {}).get('qualType', '')
                if in_catch and ('basic_string<' in value_type or value_type in ('std::string', 'string')) and children:
                    report(findings, owner, node, 'allocating text construction in error handler')
                elif enforce and signature and not nothrow(signature):
                    report(findings, owner, node, 'potentially throwing constructor or implicit conversion')
            if kind in ('CallExpr', 'CXXMemberCallExpr', 'CXXOperatorCallExpr') and enforce:
                callee = children[0] if children else {}
                while callee.get('kind') in ('ImplicitCastExpr', 'ParenExpr') and callee.get('inner'):
                    callee = callee['inner'][0]
                declaration = callee.get('referencedDecl', {})
                signature = declaration.get('type', callee.get('type', {})).get('qualType', '')
                if not nothrow(signature):
                    if declaration.get('kind') in ('FunctionDecl', 'CXXMethodDecl'):
                        report(findings, owner, node, 'call can escape noexcept: ' + declaration.get('name', '?'))
                    else:
                        report(unresolved, owner, node, 'indirect/member declaration unavailable: ' + callee.get('name', signature))
            if kind == 'CXXBindTemporaryExpr' and enforce:
                destructor = node.get('dtor', {})
                signature = destructor.get('type', {}).get('qualType', '')
                if signature and not nothrow(signature):
                    report(findings, owner, node, 'temporary destructor can escape noexcept')
                elif not signature:
                    report(unresolved, owner, node, 'temporary destructor declaration unavailable')
            for child in children:
                visit(child, protected, in_catch)
        for body in owner.get('inner', []):
            if body.get('kind') in ('CompoundStmt', 'CXXTryStmt'):
                visit(body)
    def unique(items):
        return list({json.dumps(item, sort_keys=True): item for item in items}.values())
    return {'functions': len(functions), 'findings': unique(findings), 'unresolved': unique(unresolved)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compile-commands', type=Path)
    parser.add_argument('--compiler', default='/usr/bin/clang++')
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--filter', required=True)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--allow-unresolved', action='store_true')
    parser.add_argument('--reviewed-members', type=Path,
        help='Exact multiset of independently reviewed declarations missing from the filtered AST')
    args = parser.parse_args()
    source = args.source.resolve()
    command = [args.compiler, '-std=c++20', str(source)]
    cwd = source.parent
    if args.compile_commands:
        entries = json.loads(args.compile_commands.read_text())
        entry = next(e for e in entries if Path(e['file']).resolve() == source)
        original = entry.get('arguments') or shlex.split(entry['command'])
        command, index = [], 0
        while index < len(original):
            if original[index] in ('-o', '-MF', '-MT', '-MQ'):
                index += 2
                continue
            if original[index] not in ('-c', '-MD', '-MMD', '-MP'):
                command.append(original[index])
            index += 1
        cwd = entry['directory']
    command += ['-fsyntax-only', '-Xclang', '-ast-dump=json', '-Xclang', '-ast-dump-filter=' + args.filter]
    run = subprocess.run(command, cwd=cwd, text=True, capture_output=True)
    if run.returncode:
        sys.stderr.write(run.stderr)
        return run.returncode
    result = inspect(list(documents(run.stdout)))
    if not result['functions']:
        raise SystemExit('AST filter matched no function definitions')
    if args.output:
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({'functions': result['functions'], 'findings': len(result['findings']),
                      'unresolved': len(result['unresolved'])}))
    unresolved = bool(result['unresolved']) and not args.allow_unresolved
    if args.reviewed_members:
        reviewed = json.loads(args.reviewed_members.read_text())['members']
        actual = collections.Counter(item['function'] + ': ' + item['reason'] for item in result['unresolved'])
        if dict(actual) != reviewed:
            sys.stderr.write('Unresolved member inventory changed; inspect declarations before updating it.\n')
            return 1
        unresolved = False
    return int(bool(result['findings'] or unresolved))


if __name__ == '__main__':
    sys.exit(main())
