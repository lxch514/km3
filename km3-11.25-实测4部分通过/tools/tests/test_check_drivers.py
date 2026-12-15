"""Generated registry reachability checks on isolated synthetic drivers."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]
class RegistryGateTests(unittest.TestCase):
    def run_fixture(self, change=None, configure=False, rebuild_allowlists=()):
        with tempfile.TemporaryDirectory(prefix='km3-registry-gate-') as tmp:
            root=Path(tmp); model=root/'device/drivers/mock_unit'
            for path in ('tools','device/cmake','device/drivers/mock_unit/driver','device/drivers/mock_unit/tests','device/drivers/mock_unit/tools'):
                (root/path).mkdir(parents=True,exist_ok=True)
            shutil.copy2(ROOT/'tools/check-drivers.sh',root/'tools/check-drivers.sh')
            shutil.copy2(ROOT/'device/cmake/Km3DriverRegistry.cmake',root/'device/cmake/Km3DriverRegistry.cmake')
            allowlist = ROOT/'device/cmake/ProductionDriverAllowlist.txt'
            (root/'device/cmake/ProductionDriverAllowlist.txt').write_text(
                allowlist.read_text() if allowlist.exists() else 'pmp4010\np65max_s\n')
            (root/'device/CMakeLists.txt').write_text(
                'cmake_minimum_required(VERSION 3.20)\nproject(registry_fixture NONE)\n'
                'include(cmake/Km3DriverRegistry.cmake)\nkm3_register_mock_drivers()\n'
                'file(WRITE "${CMAKE_BINARY_DIR}/targets.txt" "${KM3_REGISTERED_DRIVER_TARGETS}")\n')
            for name in ('README.md','CONTRACT.md'): (model/name).write_text('fixture\n')
            (model/'CMakeLists.txt').write_text('add_library(km3_drv_mock_unit INTERFACE)\ntarget_link_libraries(km3_drv_mock_unit INTERFACE km3_driver_api)\n')
            (model/'driver/owned.hpp').write_text('// software fixture\n')
            (model/'registration.json').write_text(json.dumps({'model':'mock_unit','header':'owned.hpp','symbol':'test::Registration','software_only':True}))
            if change: change(root,model)
            if configure:
                result = subprocess.run(['cmake', '-S', str(root/'device'), '-B', str(root/'build')],
                                        capture_output=True, text=True)
                generated = root/'build/generated/driver_registry.cpp'
                targets = root/'build/targets.txt'
                result.generated = generated.read_text() if generated.exists() else ''
                result.targets = targets.read_text() if targets.exists() else ''
                result.rebuilds = []
                if result.returncode == 0:
                    for content in rebuild_allowlists:
                        (root/'device/cmake/ProductionDriverAllowlist.txt').write_text(content)
                        built = subprocess.run(['cmake', '--build', str(root/'build'), '-j4'],
                                               capture_output=True, text=True)
                        built.generated = generated.read_text() if generated.exists() else ''
                        built.targets = targets.read_text() if targets.exists() else ''
                        result.rebuilds.append(built)
                        if built.returncode != 0:
                            break
                return result
            return subprocess.run(['bash',str(root/'tools/check-drivers.sh')],capture_output=True,text=True)
    def test_complete_registry_reaches_driver(self):
        result=self.run_fixture();self.assertEqual(result.returncode,0,result.stdout+result.stderr)
    def test_dead_branch_and_function_calls_do_not_count_as_reachable(self):
        bodies = [
            'include(cmake/Km3DriverRegistry.cmake)\nif(FALSE)\nkm3_register_mock_drivers()\nendif()\n',
            'if(FALSE)\ninclude(cmake/Km3DriverRegistry.cmake)\nendif()\nkm3_register_mock_drivers()\n',
            'include(cmake/Km3DriverRegistry.cmake)\nfunction(unused)\nkm3_register_mock_drivers()\nendfunction()\n',
            'include(cmake/Km3DriverRegistry.cmake)\nreturn()\nkm3_register_mock_drivers()\n',
        ]
        for body in bodies:
            with self.subTest(body=body):
                result=self.run_fixture(lambda r,m:(r/'device/CMakeLists.txt').write_text(body))
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
        for body in (
            '# add_subdirectory(drivers/mock_unit)\ninclude(cmake/Km3DriverRegistry.cmake)\nif(FALSE)\nkm3_register_mock_drivers()\nendif()\n',
            'if(FALSE)\nadd_subdirectory(drivers/mock_unit)\nendif()\n',
        ):
            result=self.run_fixture(lambda r,m:(r/'device/CMakeLists.txt').write_text(body))
            self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
        def dead_helper(root, model):
            helper=root/'device/cmake/Km3DriverRegistry.cmake'
            helper.write_text('if(FALSE)\n'+helper.read_text()+'\nendif()\n')
        result=self.run_fixture(dead_helper)
        self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
    def test_invalid_wiring_and_ownership_rejected(self):
        changes=[
            lambda r,m:(r/'device/CMakeLists.txt').write_text('km3_register_mock_drivers()\n'),
            lambda r,m:(r/'device/CMakeLists.txt').write_text('include(cmake/Km3DriverRegistry.cmake)\n'),
            lambda r,m:(m/'registration.json').unlink(),
            lambda r,m:(m/'registration.json').write_text(json.dumps({'model':'other','header':'owned.hpp','symbol':'test::Registration','software_only':True})),
            lambda r,m:(m/'registration.json').write_text(json.dumps({'model':'mock_unit','header':'../outside.hpp','symbol':'test::Registration','software_only':True})),
            lambda r,m:(r/'device/cmake/Km3DriverRegistry.cmake').write_text('function(km3_register_mock_drivers)\nendfunction()\n'),
            lambda r,m:(m/'CONTRACT.md').unlink(),
            lambda r,m:(m/'CMakeLists.txt').write_text('target_link_libraries(km3_drv_mock_unit PUBLIC km3_forbidden_driver)\n'),
        ]
        for index,change in enumerate(changes):
            with self.subTest(index=index):
                result=self.run_fixture(change);self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
    @staticmethod
    def set_descriptor(directory, **fields):
        path = directory/'registration.json'
        data = json.loads(path.read_text())
        data.update(fields)
        path.write_text(json.dumps(data))

    def test_runtime_flag_routes_static_registration_and_keeps_link_target(self):
        for flag in ('absent', True, False):
            with self.subTest(flag=flag):
                def change(root, model):
                    if flag != 'absent':
                        self.set_descriptor(model, runtime_enabled=flag)
                gate = self.run_fixture(change)
                self.assertEqual(gate.returncode, 0, gate.stdout+gate.stderr)
                configured = self.run_fixture(change, configure=True)
                self.assertEqual(configured.returncode, 0, configured.stdout+configured.stderr)
                runtime, offline = configured.generated.split('DriverModelRegistry BuiltinOfflineDriverRegistry()')
                expected = offline if flag is False else runtime
                other = runtime if flag is False else offline
                self.assertIn('test::Registration(),', expected)
                self.assertNotIn('test::Registration(),', other)
                self.assertIn('std::array<DriverModelRegistration,1>', expected)
                self.assertIn('std::array<DriverModelRegistration,0>', other)
                self.assertEqual(configured.targets, 'km3_drv_mock_unit')
                self.assertIn('#include "mock_unit/driver/owned.hpp"', configured.generated)

    def test_physical_allowlist_routes_active_and_offline_catalogs(self):
        for name in ('pmp4010', 'p65max_s', 'other_physical'):
            for flag in ('absent', True, False):
                with self.subTest(name=name, flag=flag):
                    def change(root, model):
                        destination = model.parent/name
                        model.rename(destination)
                        descriptor = {'model': name, 'header': 'owned.hpp',
                                      'symbol': 'test::Registration', 'software_only': False}
                        if flag != 'absent':
                            descriptor['runtime_enabled'] = flag
                        (destination/'registration.json').write_text(json.dumps(descriptor))
                        (destination/'CMakeLists.txt').write_text(
                            f'add_library(km3_drv_{name} INTERFACE)\n')
                        # Simulate a directly mounted physical target to test no duplicate add.
                        (root/'device/CMakeLists.txt').write_text(
                            'cmake_minimum_required(VERSION 3.20)\nproject(registry_fixture NONE)\n'
                            f'add_subdirectory(drivers/{name})\n'
                            'include(cmake/Km3DriverRegistry.cmake)\nkm3_register_mock_drivers()\n'
                            'file(WRITE "${CMAKE_BINARY_DIR}/targets.txt" "${KM3_REGISTERED_DRIVER_TARGETS}")\n')
                    gate = self.run_fixture(change)
                    authorized = name in ('pmp4010', 'p65max_s')
                    result = self.run_fixture(change, configure=True)
                    self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
                    runtime, offline = result.generated.split('DriverModelRegistry BuiltinOfflineDriverRegistry()')
                    self.assertEqual('test::Registration(),' in runtime, authorized and flag is not False)
                    self.assertEqual('test::Registration(),' in offline, authorized and flag is False)
                    self.assertEqual(result.targets, f'km3_drv_{name}' if authorized else '')
                    self.assertEqual(result.generated.count('test::Registration(),'), int(authorized))
                    self.assertEqual(gate.returncode == 0, authorized, gate.stdout+gate.stderr)

    def test_runtime_flag_accepts_only_json_booleans(self):
        for value in (None, 0, 1, 'true', 'false', [], {}):
            for configure in (False, True):
                with self.subTest(value=value, configure=configure):
                    result = self.run_fixture(
                        lambda r, m: self.set_descriptor(m, runtime_enabled=value), configure=configure)
                    self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
                    self.assertIn('runtime_enabled', result.stdout+result.stderr)

    def test_offline_descriptors_still_require_executable_mount_and_owned_files(self):
        def missing_header(root, model):
            (model/'driver/owned.hpp').unlink()
        def bad_symbol(root, model):
            self.set_descriptor(model, symbol='not a symbol')
        def bad_model(root, model):
            self.set_descriptor(model, model='other')
        def descriptor_symlink(root, model):
            path = model/'registration.json'
            content = path.read_text()
            path.unlink()
            (root/'descriptor.json').write_text(content)
            path.symlink_to(root/'descriptor.json')
        def driver_symlink(root, model):
            moved = root/'moved_model'
            model.rename(moved)
            model.symlink_to(moved, target_is_directory=True)
        def header_symlink(root, model):
            (root/'outside.hpp').write_text('// outside ownership\n')
            path = model/'driver/owned.hpp'
            path.unlink()
            path.symlink_to(root/'outside.hpp')
        for change in (missing_header, bad_symbol, bad_model, descriptor_symlink, driver_symlink, header_symlink):
            for configure in (False, True):
                with self.subTest(change=change.__name__, configure=configure):
                    def offline(root, model):
                        self.set_descriptor(model, runtime_enabled=False)
                        change(root, model)
                    result = self.run_fixture(offline, configure=configure)
                    self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
        bodies = (
            'include(cmake/Km3DriverRegistry.cmake)\n',
            'include(cmake/Km3DriverRegistry.cmake)\nif(FALSE)\nkm3_register_mock_drivers()\nendif()\n',
            'include(cmake/Km3DriverRegistry.cmake)\nfunction(unused)\nkm3_register_mock_drivers()\nendfunction()\n',
        )
        for body in bodies:
            def omitted_mount(root, model):
                self.set_descriptor(model, runtime_enabled=False)
                (root/'device/CMakeLists.txt').write_text(body)
            result = self.run_fixture(omitted_mount)
            self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
        for fragment in ('add_subdirectory("drivers/${model}")',
                         'list(APPEND targets km3_drv_${model})'):
            def dead_helper(root, model):
                self.set_descriptor(model, runtime_enabled=False)
                helper = root/'device/cmake/Km3DriverRegistry.cmake'
                helper.write_text(helper.read_text().replace(fragment, 'if(FALSE)\n'+fragment+'\nendif()'))
            result = self.run_fixture(dead_helper)
            self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)

    @staticmethod
    def physical_fixture(root, model, name='pmp4010'):
        destination = model.parent/name
        model.rename(destination)
        RegistryGateTests.set_descriptor(destination, model=name, software_only=False)
        (destination/'CMakeLists.txt').write_text(f'add_library(km3_drv_{name} INTERFACE)\n')
        return destination

    def test_allowlist_add_one_line_authorizes_new_physical_fixture(self):
        def change(root, model):
            self.physical_fixture(root, model, 'future_physical')
            path = root/'device/cmake/ProductionDriverAllowlist.txt'
            path.write_text(path.read_text()+'future_physical')
        gate = self.run_fixture(change)
        configured = self.run_fixture(change, configure=True)
        self.assertEqual(configured.returncode, 0, configured.stdout+configured.stderr)
        runtime, offline = configured.generated.split('DriverModelRegistry BuiltinOfflineDriverRegistry()')
        self.assertIn('test::Registration(),', runtime)
        self.assertNotIn('test::Registration(),', offline)
        self.assertEqual(configured.targets, 'km3_drv_future_physical')
        self.assertEqual(gate.returncode, 0, gate.stdout+gate.stderr)

    def test_invalid_allowlist_fails_closed_for_both_consumers(self):
        for content in ('', '\n', 'pmp4010\npmp4010\n', 'pmp4010\n\np65max_s\n',
                        '../escape\n', 'pmp4010;p65max_s\n', ' pmp4010\n',
                        'pmp4010 # granted\n', 'PMP4010\n', 'pmp4010\r\n', 'pmp4010\x00\n'):
            for configure in (False, True):
                with self.subTest(content=content, configure=configure):
                    result = self.run_fixture(lambda r, m:
                        (r/'device/cmake/ProductionDriverAllowlist.txt').write_bytes(content.encode()),
                        configure=configure)
                    self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
                    self.assertIn('allowlist', (result.stdout+result.stderr).lower())

        # The legacy direct/native mount without a descriptor must not bypass
        # validation of the framework source either.
        def direct_without_descriptor(root, model):
            (model/'registration.json').unlink()
            (root/'device/cmake/ProductionDriverAllowlist.txt').write_text('invalid entry\n')
            (root/'device/CMakeLists.txt').write_text('add_subdirectory(drivers/mock_unit)\n')
        result = self.run_fixture(direct_without_descriptor)
        self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
        self.assertIn('allowlist', (result.stdout+result.stderr).lower())

    def test_missing_or_symlink_allowlist_fails_closed(self):
        for linked in (False, True):
            for configure in (False, True):
                with self.subTest(linked=linked, configure=configure):
                    def change(root, model):
                        path = root/'device/cmake/ProductionDriverAllowlist.txt'
                        content = path.read_text()
                        path.unlink()
                        if linked:
                            (root/'substitute.txt').write_text(content)
                            path.symlink_to(root/'substitute.txt')
                    result = self.run_fixture(change, configure=configure)
                    self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
                    self.assertIn('allowlist', (result.stdout+result.stderr).lower())

    def test_allowlist_has_no_caller_or_descriptor_override(self):
        def change(root, model):
            destination = self.physical_fixture(root, model, 'unapproved')
            self.set_descriptor(destination, production_approved=True,
                                production_allowlist='substitute.txt')
            (root/'substitute.txt').write_text('unapproved\n')
            path = root/'device/CMakeLists.txt'
            path.write_text(path.read_text().replace('include(cmake/',
                'set(KM3_PRODUCTION_DRIVER_ALLOWLIST "${CMAKE_SOURCE_DIR}/../substitute.txt")\n'
                'set(production_allowlist "${CMAKE_SOURCE_DIR}/../substitute.txt")\ninclude(cmake/'))
        gate = self.run_fixture(change)
        self.assertNotEqual(gate.returncode, 0, gate.stdout+gate.stderr)
        configured = self.run_fixture(change, configure=True)
        self.assertEqual(configured.returncode, 0, configured.stdout+configured.stderr)
        self.assertNotIn('test::Registration(),', configured.generated)
        self.assertEqual(configured.targets, '')

    def test_allowlist_change_reconfigures_on_regular_build(self):
        result = self.run_fixture(self.physical_fixture, configure=True,
            rebuild_allowlists=('p65max_s\n', 'pmp4010\np65max_s\n', 'invalid entry\n'))
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        self.assertIn('test::Registration(),', result.generated)
        self.assertEqual(len(result.rebuilds), 3)
        removed, restored, invalid = result.rebuilds
        self.assertEqual(removed.returncode, 0, removed.stdout+removed.stderr)
        self.assertNotIn('test::Registration(),', removed.generated)
        self.assertEqual(removed.targets, '')
        self.assertEqual(restored.returncode, 0, restored.stdout+restored.stderr)
        self.assertIn('test::Registration(),', restored.generated)
        self.assertEqual(restored.targets, 'km3_drv_pmp4010')
        self.assertNotEqual(invalid.returncode, 0, invalid.stdout+invalid.stderr)
        self.assertIn('allowlist', (invalid.stdout+invalid.stderr).lower())

    def test_authorized_physical_descriptor_guards_are_preserved(self):
        mutations = (
            lambda r, m: (m/'driver/owned.hpp').unlink(),
            lambda r, m: self.set_descriptor(m, model='wrong'),
            lambda r, m: self.set_descriptor(m, symbol='invalid symbol'),
            lambda r, m: self.set_descriptor(m, software_only='false'),
            lambda r, m: self.set_descriptor(m, runtime_enabled='true'),
            lambda r, m: (m/'CMakeLists.txt').write_text('# missing target\n'),
        )
        for index, mutate in enumerate(mutations):
            for configure in (False, True):
                if index == 5 and not configure:
                    continue  # Target creation is executed by CMake, not inferred by the shell gate.
                with self.subTest(index=index, configure=configure):
                    def change(root, model):
                        destination = self.physical_fixture(root, model)
                        mutate(root, destination)
                    result = self.run_fixture(change, configure=configure)
                    self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_allowlist_does_not_require_absent_model_directories(self):
        # Both production entries are absent; project(NONE) and software still work.
        result = self.run_fixture(configure=True)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        self.assertEqual(result.targets, 'km3_drv_mock_unit')
        self.assertIn('test::Registration(),', result.generated)


    @staticmethod
    def remove_fixture_drivers(root, model, layout):
        shutil.rmtree(model)
        if layout == 'template_only':
            (model.parent/'_template').mkdir()
        elif layout == 'absent':
            model.parent.rmdir()

    def test_zero_models_reject_invalid_missing_and_empty_allowlist(self):
        for layout in ('empty', 'template_only', 'absent'):
            for state in ('invalid', 'missing', 'empty'):
                for configure in (False, True):
                    with self.subTest(layout=layout, state=state, configure=configure):
                        def change(root, model):
                            self.remove_fixture_drivers(root, model, layout)
                            path = root/'device/cmake/ProductionDriverAllowlist.txt'
                            if state == 'missing':
                                path.unlink()
                            else:
                                path.write_text('invalid entry\n' if state == 'invalid' else '')
                        result = self.run_fixture(change, configure=configure)
                        self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
                        self.assertIn('allowlist', (result.stdout+result.stderr).lower())

    def test_zero_models_accept_valid_allowlist(self):
        for layout in ('empty', 'template_only', 'absent'):
            for configure in (False, True):
                with self.subTest(layout=layout, configure=configure):
                    result = self.run_fixture(lambda r, m:
                        self.remove_fixture_drivers(r, m, layout), configure=configure)
                    self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
                    if configure:
                        self.assertEqual(result.targets, '')
                        self.assertEqual(result.generated.count('std::array<DriverModelRegistration,0>'), 2)

if __name__=='__main__': unittest.main()
