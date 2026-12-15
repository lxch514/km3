"""Multi entry and frozen package identity, without loading a native library."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch,MagicMock
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from lift_bench import __main__ as cli
from lift_bench.multi_app import MultiBenchApp


class MultiCliTests(unittest.TestCase):
    def test_multi_once_and_non_tty_have_no_io_or_library(self):
        with tempfile.TemporaryDirectory() as directory:
            for flags in (['--once'],['--no-tui'],['--ascii','--rows','20','--cols','60']):
                out=io.StringIO()
                with contextlib.redirect_stdout(out),patch('lift_bench.multi_abi.C.CDLL') as lib:
                    self.assertEqual(cli.main(['--multi','--mock','--library','/never.so','--log-root',directory+'/logs',*flags]),0)
                    lib.assert_not_called()
                self.assertIn('多电机',out.getvalue())
                self.assertNotIn('\x1b',out.getvalue())
                self.assertFalse((Path(directory)/'logs').exists())
    def test_release_identity_exact_manifest_or_unknown(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory);module=root/'tools/lift_bench'
            self.assertEqual(cli.release_identity(module),dict(source_sha='unknown',manifest_sha256='unknown'))
            raw=json.dumps(dict(source_sha='a'*40)).encode()
            (root/'MANIFEST.json').write_bytes(raw)
            self.assertEqual(cli.release_identity(module),dict(source_sha='a'*40,manifest_sha256=hashlib.sha256(raw).hexdigest()))
            (root/'MANIFEST.json').write_text('{invalid')
            self.assertEqual(cli.release_identity(module)['source_sha'],'unknown')
    def test_multi_session_actual_members_and_canonical_config_hash(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory);(root/'MANIFEST.json').write_text(json.dumps(dict(source_sha='b'*40)))
            captured=[]
            def run(app):
                members={0:[dict(id=7,scale=5.,minimum=-12.,maximum=15.)],1:[]}
                app.backend_factory(members,0)
                captured.append(app.logger)
                app.logger.close()
                return 0
            with patch.object(cli,'__file__',str(root/'tools/lift_bench/__main__.py')),patch('sys.stdin.isatty',return_value=True),patch('sys.stdout.isatty',return_value=True),patch.object(MultiBenchApp,'run',run),patch('lift_bench.multi_abi.MultiBackend') as backend:
                self.assertEqual(cli.main(['--multi','--mock','--library','/never.so','--log-root',str(root/'logs')]),0)
                self.assertEqual(backend.call_count,1)
            session=next((root/'logs').glob('*/session.json'))
            obj=json.loads(session.read_text())
            self.assertEqual(obj['source_sha'],'b'*40)
            self.assertEqual(obj['members']['0'][0]['id'],7)
            self.assertEqual(obj['linear_speed_abi_version'],1)
            self.assertEqual(obj['units'],dict(A='mm / mm/s',B='deg / deg/s'))
            actual=dict(settings=obj['settings'],members=obj['members'],powered_b_mask=0)
            self.assertEqual(obj['config_sha'],hashlib.sha256(json.dumps(actual,sort_keys=True,separators=(',',':')).encode()).hexdigest())
            events=[json.loads(row) for row in session.with_name('ui-events.jsonl').read_text().splitlines()]
            opened=next(r for r in events if r['event']=='working_set_open_requested')
            metadata=next(r for r in events if r['event']=='session_metadata')['metadata']
            self.assertEqual(metadata['units'],dict(A='mm / mm/s',B='deg / deg/s'))
            self.assertEqual(metadata['abi']['linear_speed'],1)
            self.assertEqual(opened['config_sha'],obj['config_sha'])
            self.assertEqual(captured[0].status()['errors'],0)


if __name__=='__main__':unittest.main()
