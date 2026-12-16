#!/usr/bin/env python3
"""Build selection preserves every required full-gate suite and fixture."""
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location('full_gates', Path(__file__).with_name('run-v3-http3-full-gates.py'))
GATES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GATES)


class NativeBuildSelection(unittest.TestCase):
    def test_source_first_and_all_automake_program_selections_are_bounded(self):
        commands = []
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / 'build'
            build.mkdir()
            (build / 'config.h').write_text('#define NATIVE_V3_TLS 1\n')
            with patch.object(GATES, 'checked', side_effect=lambda command, *_: commands.append(command) or {}), \
                    patch.object(GATES, 'run_native_suites', return_value={}), \
                    patch.object(GATES, 'build_configuration', return_value={}), \
                    patch.object(GATES, 'evidence_tree', return_value=[]):
                GATES.native_stage(build, GATES.ON_SUITES, root / 'stage', fixtures=True)
        self.assertEqual(commands[0], ['make', '-j4', '-C', build / 'src'])
        targets = GATES.ON_SUITES + ['http3_udp_fixture', 'http3_semantic_parity_fixture', 'quic_interop_endpoint']
        for variable in ('TESTS', 'check_PROGRAMS', 'noinst_PROGRAMS'):
            self.assertIn(variable + '=' + ' '.join(targets), commands[1])
        self.assertEqual(commands[1][-len(targets):], targets)


class EndpointImagePackaging(unittest.TestCase):
    """The pinned base image carries OpenSSL 3.0; the packaged endpoint must
    verneed-resolve the provider's OPENSSL_3.5.0 symbols from /providerlib."""

    def prepare(self, temporary):
        root = Path(temporary)
        provider = root / 'provider/lib'
        provider.mkdir(parents=True)
        real_ssl = root / 'provider/real/libssl.so.3.5.0'
        real_ssl.parent.mkdir(parents=True)
        real_ssl.write_bytes(b'provider-libssl-bytes')
        real_crypto = root / 'provider/real/libcrypto.so.3.5.0'
        real_crypto.write_bytes(b'provider-libcrypto-bytes')
        (provider / 'libssl.so.3').symlink_to(real_ssl)
        (provider / 'libcrypto.so.3').symlink_to(real_crypto)
        build = root / 'tls-on-build/test'
        build.mkdir(parents=True)
        endpoint = build / 'quic_interop_endpoint'
        endpoint.write_bytes(b'\x7fELF-endpoint')
        return root, provider, endpoint

    def run_image_build(self, root, endpoint, ldd_stdout):
        args = type('Args', (), {'tls_on_build': root / 'tls-on-build',
                                 'provider_prefix': root / 'provider',
                                 'server_image': 'libhttpserver-ci-test'})()
        docker = []
        receipts = {'inspect': '[{"Id": "sha256:testimage"}]',
                    'sha256sum': GATES.digest(endpoint) + '  /quic_interop_endpoint\n',
                    'ldd': ldd_stdout}
        receipt_commands = []
        with patch.object(GATES, 'checked', side_effect=lambda command, *_: docker.append(command) or {}), \
                patch.object(GATES, 'tool_receipt', side_effect=lambda command: receipt_commands.append(command) or {'stdout': receipts['inspect' if 'inspect' in command else 'sha256sum' if 'sha256sum' in command else 'ldd']}):
            (root / 'gate-output').mkdir()
            identities = GATES.build_endpoint_image(args, root / 'gate-output')
        return identities, docker, receipt_commands

    def test_provider_libraries_ride_along_and_resolve_inside_the_image(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, provider, endpoint = self.prepare(temporary)
            identities, docker, receipt_commands = self.run_image_build(root, endpoint,
                '/providerlib/libssl.so.3 (0x00007f)\n/lib/x86_64-linux-gnu/libc.so.6 (0x00007f)\n/providerlib/libcrypto.so.3 (0x00007f)\n')
            context = root / 'gate-output/endpoint-context'
            dockerfile = (context / 'Dockerfile').read_text()
            self.assertIn('COPY providerlib/ /providerlib/', dockerfile)
            copied = context / 'providerlib/libssl.so.3'
            self.assertTrue(copied.is_file() and not copied.is_symlink())
            self.assertEqual(copied.read_bytes(), b'provider-libssl-bytes')
            self.assertEqual((context / 'providerlib/libcrypto.so.3').read_bytes(), b'provider-libcrypto-bytes')
            self.assertEqual(docker[0][:2], ['docker', 'build'])
            self.assertEqual(identities['endpoint_sha256'], GATES.digest(endpoint))
            ldd = next(command for command in receipt_commands if '/bin/sh' in [str(part) for part in command])
            self.assertIn('--network', ldd[:10])
            self.assertIn('--entrypoint', ldd[:14])

    def test_missing_provider_library_fails_before_the_image_is_built(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, provider, endpoint = self.prepare(temporary)
            (provider / 'libcrypto.so.3').unlink()
            with self.assertRaises(GATES.GateFailure) as raised:
                self.run_image_build(root, endpoint, '')
            self.assertIn('libcrypto.so.3', str(raised.exception))

    def test_endpoint_resolving_system_openssl_fails_the_oracle(self):
        with tempfile.TemporaryDirectory() as temporary:
            root, provider, endpoint = self.prepare(temporary)
            with self.assertRaises(GATES.GateFailure) as raised:
                self.run_image_build(root, endpoint,
                    '/lib/x86_64-linux-gnu/libssl.so.3 (0x00007f)\n/lib/x86_64-linux-gnu/libcrypto.so.3 (0x00007f)\n')
            self.assertIn('/providerlib', str(raised.exception))


if __name__ == '__main__':
    unittest.main()
