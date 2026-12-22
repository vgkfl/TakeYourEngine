"""Read integral constants from local Clang AST; never execute author code."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def constants(compiler, root, includes, source, namespace='TYE_AuthorConstants', definitions=()):
    with tempfile.TemporaryDirectory(prefix='tye-author-constants-') as temporary:
        header=Path(temporary)/'constants.cpp'
        header.write_text(source,encoding='utf-8')
        command=[compiler,'-std=c++20','-x','c++','-fsyntax-only','-Xclang','-ast-dump=json','-Xclang','-ast-dump-filter='+namespace]
        command += ['-D'+d for d in definitions]
        for include in dict.fromkeys(includes):command += ['-I',str(include)]
        if sys.platform=='darwin':
            sdk=subprocess.run(['/usr/bin/xcrun','--sdk','macosx','--show-sdk-path'],capture_output=True,text=True,check=True).stdout.strip()
            command += ['-isysroot',sdk]
        result=subprocess.run(command+[str(header)],cwd=root,capture_output=True,text=True,timeout=120)
        if result.returncode:raise ValueError('Cannot inspect author contracts: '+result.stderr.strip())
        values={}
        def value(node):
            if node.get('kind')=='ConstantExpr' and 'value' in node:return int(node['value'])
            for child in node.get('inner',[]):
                result=value(child)
                if result is not None:return result
        def walk(node):
            if node.get('kind')=='EnumConstantDecl':
                name=node['name'];integer=value(node)
                if integer is None:raise ValueError('Author constant is not an integral constant expression: '+name)
                if name in values and values[name]!=integer:raise ValueError('Conflicting author constant: '+name)
                values[name]=integer
            for child in node.get('inner',[]):walk(child)
        decoder=json.JSONDecoder();offset=0
        while offset<len(result.stdout):
            while offset<len(result.stdout) and result.stdout[offset].isspace():offset+=1
            if offset==len(result.stdout):break
            node,offset=decoder.raw_decode(result.stdout,offset);walk(node)
        return values
