import tempfile
import json
import unittest
from pathlib import Path
from CheckHeaderOwnership import audit

class OwnershipTests(unittest.TestCase):
    def check(self, directive, destination='engine/source/Executor/include/coreOnly/tye/executor/Private.hpp', shared=False, alias=False):
        with tempfile.TemporaryDirectory(prefix='tye-header-owner-') as directory:
            root = Path(directory)
            target = root / destination
            target.parent.mkdir(parents=True)
            target.write_text('// fixture\n')
            source = root / ('engine/source/Executor/include/coreOnly/tye/execution/Shared.hpp' if shared else 'engine/source/WorldManager/control/Consumer.cpp')
            source.parent.mkdir(parents=True, exist_ok=True)
            if alias:
                (source.parent / 'Alias.hpp').symlink_to(target)
            source.write_text(directive + '\n')
            with self.assertRaisesRegex(ValueError, 'executor-private|cross-owner private'):
                audit(root)

    def test_logical_whitespace(self):
        self.check('# include <Executor/include/coreOnly/tye/executor/Private.hpp>')

    def test_transitive_contract_tab(self):
        self.check('#\tinclude <Executor/include/coreOnly/tye/executor/Private.hpp>', shared=True)

    def test_relative_private(self):
        self.check('#include "../../Executor/core/Private.hpp"', destination='engine/source/Executor/core/Private.hpp')

    def test_symlink_private(self):
        self.check('#include "Alias.hpp"', destination='engine/source/Executor/core/Private.hpp', alias=True)

    def test_own_private_and_public_contract(self):
        with tempfile.TemporaryDirectory(prefix='tye-header-owner-') as directory:
            root = Path(directory)
            for name, text in {
                'engine/source/WorldManager/control/Consumer.cpp': '# include "../core/Private.hpp"\n#include <Executor/include/Interface/tye/fixture/Api.hpp>',
                'engine/source/WorldManager/core/Private.hpp': '// owner only',
                'engine/source/Executor/include/Interface/tye/fixture/Api.hpp': '// public',
            }.items():
                file = root / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text(text)
            audit(root)

    def test_public_alias_to_same_owner_core_only(self):
        with tempfile.TemporaryDirectory(prefix='tye-header-owner-') as directory:
            root = Path(directory)
            target = root / 'engine/source/Executor/include/coreOnly/tye/executor/Private.hpp'
            target.parent.mkdir(parents=True)
            target.write_text('// private contract\n')
            alias = root / 'engine/source/Executor/include/Interface/tye/executor/Alias.hpp'
            alias.parent.mkdir(parents=True)
            alias.symlink_to(target)
            with self.assertRaisesRegex(ValueError, 'escapes owner category'):
                audit(root)

    def test_old_spelling_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-header-owner-') as directory:
            root = Path(directory)
            source = root / 'engine/source/WorldManager/Consumer.cpp'
            source.parent.mkdir(parents=True)
            source.write_text('#include <tye/fixture/Api.hpp>\n')
            with self.assertRaisesRegex(ValueError, 'obsolete owner-less'):
                audit(root)

    def test_unknown_owner_contract_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-header-owner-') as directory:
            root = Path(directory)
            source = root / 'engine/source/WorldManager/Consumer.cpp'
            source.parent.mkdir(parents=True)
            source.write_text('#include <Unknown/include/Interface/tye/fixture/Api.hpp>\n')
            with self.assertRaisesRegex(ValueError, 'unresolved local contract'):
                audit(root)

    def test_package_runtime_core_only_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            for name, text in {
                'engine/source/Executor/include/coreOnly/tye/executor/Private.hpp': '// private contract',
                'packages/Probe/Runtime/Probe/module.cpp': '#include <Executor/include/coreOnly/tye/executor/Private.hpp>',
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            with self.assertRaisesRegex(ValueError, 'non-kernel consumer of coreOnly'):
                audit(root)

    def test_package_runtime_cross_owner_private_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            for name, text in {
                'packages/Provider/Runtime/Provider/base/Private.hpp': '// private implementation',
                'packages/Consumer/Runtime/Consumer/module.cpp': '#include "../../../Provider/Runtime/Provider/base/Private.hpp"',
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            with self.assertRaisesRegex(ValueError, 'cross-owner private'):
                audit(root)

    def test_package_public_alias_to_private_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            target = root / 'packages/Probe/Runtime/Probe/include/coreOnly/tye/probe/Private.hpp'
            target.parent.mkdir(parents=True)
            target.write_text('// private contract')
            alias = root / 'packages/Probe/Runtime/Probe/include/Interface/tye/probe/Alias.hpp'
            alias.parent.mkdir(parents=True)
            alias.symlink_to(target)
            with self.assertRaisesRegex(ValueError, 'escapes owner category'):
                audit(root)

    def test_package_own_private_and_public_contract(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            for name, text in {
                'engine/source/Executor/include/Interface/tye/fixture/Api.hpp': '// public contract',
                'packages/Probe/Runtime/Probe/base/Private.hpp': '// same owner',
                'packages/Probe/Runtime/Probe/module.cpp': '#include "base/Private.hpp"\n#include <Executor/include/Interface/tye/fixture/Api.hpp>',
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            audit(root)

    def test_package_group_preserves_declared_contract_owner(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            canonical = 'packages/Views/Runtime/Views/include/Interface/tye/view/Api.hpp'
            for name, text in {
                canonical: '// stable public contract',
                'packages/Views/Runtime/Views/module.cpp': '#include <LegacyView/include/Interface/tye/view/Api.hpp>',
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            mapping = root / 'cmake/modules/OwnedHeaderMap.json'
            mapping.parent.mkdir(parents=True)
            mapping.write_text(json.dumps([{'canonical': canonical, 'owner': 'LegacyView',
                'category': 'Interface', 'include': 'LegacyView/include/Interface/tye/view/Api.hpp'}]))
            audit(root)

    def test_duplicate_canonical_owner_rejected(self):
        with tempfile.TemporaryDirectory(prefix='tye-package-header-owner-') as directory:
            root = Path(directory)
            canonical = 'packages/Views/Runtime/Views/include/Interface/tye/view/Api.hpp'
            path = root / canonical
            path.parent.mkdir(parents=True)
            path.write_text('// one physical contract')
            mapping = root / 'cmake/modules/OwnedHeaderMap.json'
            mapping.parent.mkdir(parents=True)
            mapping.write_text(json.dumps([{'canonical': canonical, 'owner': name,
                'category': 'Interface', 'include': name + '/include/Interface/tye/view/Api.hpp'}
                for name in ('First', 'Second')]))
            with self.assertRaisesRegex(ValueError, 'inventory differs'):
                audit(root)

if __name__ == '__main__':
    unittest.main()
