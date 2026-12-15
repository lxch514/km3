"""Check the dependency gate on a small local fixture, without repo traversal."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parents[1] / 'check-deps.sh'


class DependencyGateTests(unittest.TestCase):
    def run_gate(self, packages, unknown=False):
        with tempfile.TemporaryDirectory(prefix='km3-check-deps-') as directory:
            root = pathlib.Path(directory)
            for path in ('tools', 'device', 'server', 'common/cmake'):
                (root / path).mkdir(parents=True, exist_ok=True)
            shutil.copy2(SCRIPT, root / 'tools/check-deps.sh')
            (root / 'tools/install-deps.sh').write_text('install_group "fixture" ' + ' '.join(packages) + '\n')
            (root / 'device/CMakeLists.txt').write_text('include(../common/cmake/Deps.cmake)\n')
            (root / 'server/CMakeLists.txt').write_text(
                'km3_find_boost_headers()\n'
                'find_package(Python3 COMPONENTS Interpreter)\n'
                'km3_pkg_dependency(km3_libpq KM3_LIBPQ libpq)\n')
            (root / 'common/CMakeLists.txt').write_text('km3_pkg_dependency(sodium_target sodium libsodium)\n')
            body = ('find_package(PkgConfig REQUIRED)\n'
                    'km3_pkg_dependency(zmq_target zmq libzmq)\n'
                    'km3_pkg_dependency(proto_target proto protobuf)\n'
                    'km3_pkg_dependency(pq_target pq libpqxx)\n')
            if unknown:
                body += 'km3_pkg_dependency(extra_target extra unknown_fixture)\n'
            (root / 'common/cmake/Deps.cmake').write_text(body)
            return subprocess.run(['bash', str(root / 'tools/check-deps.sh')],
                                  text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    packages = ['pkg-config', 'libzmq3-dev', 'libprotobuf-dev', 'libsodium-dev',
                'libpqxx-dev', 'libboost-dev', 'python3', 'libpq-dev']

    def test_complete_fixture_passes(self):
        result = self.run_gate(self.packages)
        self.assertEqual(result.returncode, 0, result.stdout)
        for name in ('libzmq', 'protobuf', 'libsodium', 'libpqxx', 'PkgConfig', 'Boost'):
            self.assertIn(name, result.stdout)
        self.assertRegex(result.stdout, r'Python3\s+OK\s+\(python3\)')
        self.assertRegex(result.stdout, r'libpq\s+OK\s+\(libpq-dev\)')

    def test_each_missing_package_fails(self):
        for package in self.packages:
            with self.subTest(package=package):
                result = self.run_gate([p for p in self.packages if p != package])
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn('缺失', result.stdout)
                if package in ('python3', 'libpq-dev'):
                    dependency = {'python3': 'Python3', 'libpq-dev': 'libpq'}[package]
                    self.assertRegex(result.stdout, rf'{dependency}\s+缺失')

    def test_unknown_dependency_remains_explicit(self):
        result = self.run_gate(self.packages, unknown=True)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('unknown_fixture', result.stdout)
        self.assertIn('需人工确认', result.stdout)


if __name__ == '__main__':
    unittest.main()
