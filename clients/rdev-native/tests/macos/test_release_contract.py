import shutil
import stat
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RELEASE_SH = REPO_ROOT / "macos" / "release.sh"
RELEASE_YML = REPO_ROOT / ".github" / "workflows" / "release.yml"
TEAM_ID = "ABCDE12345"
DEV_ID = f"Developer ID Application: TailRemote Test ({TEAM_ID})"


def _write_exe(path: Path, content: str) -> None:
    path.write_text(textwrap.dedent(content).lstrip("\n"), encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def _extract_step_block(yml: str, step_name: str) -> str:
    marker = f"      - name: {step_name}\n"
    start = yml.index(marker)
    rest = yml[start + len(marker) :]
    end = len(rest)
    for idx, line in enumerate(rest.splitlines(keepends=True)):
        if line.startswith("      - ") or (line.startswith("  ") and not line.startswith("    ")):
            end = sum(len(l) for l in rest.splitlines(keepends=True)[:idx])
            break
    return rest[:end]


def _extract_step_run(yml: str, step_name: str) -> str:
    block = _extract_step_block(yml, step_name)
    lines = block.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "run: |":
            body = []
            for sub in lines[i + 1 :]:
                if sub and not sub.startswith("          "):
                    break
                body.append(sub[10:] if sub.startswith("          ") else "")
            return "\n".join(body)
    raise AssertionError(f"Could not find 'run: |' in step {step_name!r}")


class MacOSReleaseContractTest(unittest.TestCase):
    def _run_release(self, env_overrides: dict[str, str | None], stub_env: dict[str, str] | None = None):
        with tempfile.TemporaryDirectory(prefix="tailremote-release-test-") as tmp:
            root = Path(tmp)
            macos_dir = root / "macos"
            pkg_dir = macos_dir / "Packaging"
            scripts_dir = root / "tailrtc" / "scripts"
            stub_bin = root / "stub-bin"
            for d in (pkg_dir, scripts_dir, stub_bin):
                d.mkdir(parents=True, exist_ok=True)

            shutil.copy2(RELEASE_SH, macos_dir / "release.sh")
            (macos_dir / "release.sh").chmod(0o755)
            shutil.copy2(REPO_ROOT / "macos" / "Packaging" / "Info.plist", pkg_dir / "Info.plist")

            log_file = root / "calls.log"
            _write_exe(
                scripts_dir / "build_mbedtls_min.sh",
                f"""
                #!/bin/bash
                echo "build_mbedtls_min" >> "{log_file}"
                """,
            )
            _write_exe(
                macos_dir / "build.sh",
                f"""
                #!/bin/bash
                set -euo pipefail
                echo "build.sh SIGN_IDENTITY=${{SIGN_IDENTITY:-}} HARDENED_RUNTIME=${{HARDENED_RUNTIME:-}}" >> "{log_file}"
                app="$PWD/.build/TailRemote.app"
                mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources/Web"
                printf 'binary' > "$app/Contents/MacOS/TailRemote"
                printf '<html></html>' > "$app/Contents/Resources/Web/index.html"
                """,
            )
            _write_exe(
                stub_bin / "security",
                """
                #!/bin/bash
                [[ "${STUB_SECURITY_FAIL:-0}" == "1" ]] && exit 1
                printf '%s\n' "${STUB_IDENTITIES:-}"
                """,
            )
            _write_exe(
                stub_bin / "hdiutil",
                """
                #!/bin/bash
                printf 'dmg' > "${@: -1}"
                """,
            )
            _write_exe(
                stub_bin / "ditto",
                """
                #!/bin/bash
                printf 'zip' > "${@: -1}"
                """,
            )
            _write_exe(
                stub_bin / "xz",
                """
                #!/bin/bash
                cat >/dev/null
                printf 'xz'
                """,
            )
            _write_exe(
                stub_bin / "codesign",
                f"""
                #!/bin/bash
                echo "codesign $*" >> "{log_file}"
                target="${{@: -1}}"
                is_dmg=0
                [[ "$target" == *.dmg ]] && is_dmg=1
                if [[ "$1" == "--verify" ]]; then
                    [[ "$is_dmg" == "0" && "${{STUB_CODESIGN_VERIFY_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_CODESIGN_VERIFY_DMG_FAIL:-0}}" == "1" ]] && exit 1
                    exit 0
                fi
                if [[ "$1" == "-dv" ]]; then
                    if [[ "$is_dmg" == "1" && -n "${{STUB_CODESIGN_DMG_META:-}}" ]]; then
                        printf '%s\n' "${{STUB_CODESIGN_DMG_META}}" >&2
                    else
                        printf '%s\n' "${{STUB_CODESIGN_META:-}}" >&2
                    fi
                    exit 0
                fi
                exit 0
                """,
            )
            _write_exe(
                stub_bin / "xcrun",
                f"""
                #!/bin/bash
                echo "xcrun $*" >> "{log_file}"
                target="${{@: -1}}"
                is_dmg=0
                [[ "$target" == *.dmg ]] && is_dmg=1
                if [[ "$1" == "notarytool" && "${{STUB_NOTARY_FAIL:-0}}" == "1" ]]; then
                    exit 1
                fi
                if [[ "$1" == "stapler" && "$2" == "staple" ]]; then
                    [[ "$is_dmg" == "0" && "${{STUB_STAPLE_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_STAPLE_DMG_FAIL:-0}}" == "1" ]] && exit 1
                fi
                if [[ "$1" == "stapler" && "$2" == "validate" ]]; then
                    [[ "$is_dmg" == "0" && "${{STUB_VALIDATE_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_VALIDATE_DMG_FAIL:-0}}" == "1" ]] && exit 1
                fi
                exit 0
                """,
            )
            _write_exe(
                stub_bin / "spctl",
                f"""
                #!/bin/bash
                echo "spctl $*" >> "{log_file}"
                if [[ "${{@: -1}}" == *.dmg ]]; then
                    [[ "${{STUB_SPCTL_DMG_FAIL:-0}}" == "1" ]] && exit 1
                else
                    [[ "${{STUB_SPCTL_APP_FAIL:-0}}" == "1" ]] && exit 1
                fi
                exit 0
                """,
            )

            default_meta = "\n".join(
                [
                    "CodeDirectory v=20500 size=100 flags=0x10000(runtime) hashes=1+2",
                    f"Authority={DEV_ID}",
                    "Timestamp=Dec 15, 2026 at 00:00:00",
                    f"TeamIdentifier={TEAM_ID}",
                ]
            )
            env = {
                "PATH": f"{stub_bin}:/usr/bin:/bin:/usr/sbin:/sbin",
                "ARCH": "arm64",
                "NOTARY_PROFILE": "tailremote-ci",
                "APPLE_TEAM_ID": TEAM_ID,
                "STUB_IDENTITIES": f'  1) 0123456789ABCDEF "{DEV_ID}"\n     1 valid identities found',
                "STUB_CODESIGN_META": default_meta,
            }
            if stub_env:
                env.update(stub_env)
            for k, v in env_overrides.items():
                if v is None:
                    env.pop(k, None)
                else:
                    env[k] = v

            proc = subprocess.run(
                ["bash", str(macos_dir / "release.sh")],
                cwd=macos_dir,
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            calls = log_file.read_text(encoding="utf-8") if log_file.exists() else ""
            dist_files = sorted(p.name for p in (macos_dir / "dist").glob("*")) if (macos_dir / "dist").exists() else []
            return proc, calls, dist_files

    def test_succeeds_when_signed_notarized_and_verified(self):
        proc, calls, dist_files = self._run_release({})
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(f"SIGN_IDENTITY={DEV_ID} HARDENED_RUNTIME=1", calls)
        self.assertIn("xcrun notarytool submit", calls)
        self.assertIn("xcrun stapler validate", calls)
        self.assertIn("spctl -a -t exec -vvv", calls)
        self.assertIn("spctl -a -t open --context context:primary-signature -vvv", calls)
        self.assertTrue(any(f.endswith(".dmg") for f in dist_files))
        self.assertTrue(any(f.endswith(".zip") for f in dist_files))
        self.assertTrue(any(f.endswith(".tar.xz") for f in dist_files))

    def test_fails_before_build_on_missing_or_invalid_credentials(self):
        cases = [
            ({"NOTARY_PROFILE": None}, {}),
            ({}, {"STUB_IDENTITIES": "     0 valid identities found"}),
            ({"SIGN_IDENTITY": "-"}, {}),
            ({"APPLE_TEAM_ID": "WRONG99999"}, {}),
        ]
        for env_overrides, stub_env in cases:
            with self.subTest(env_overrides=env_overrides, stub_env=stub_env):
                proc, calls, _ = self._run_release(env_overrides, stub_env)
                self.assertNotEqual(proc.returncode, 0)
                self.assertEqual(calls, "")

    def test_fails_on_every_artifact_trust_gate(self):
        gate_flags = [
            "STUB_NOTARY_FAIL",
            "STUB_STAPLE_APP_FAIL",
            "STUB_STAPLE_DMG_FAIL",
            "STUB_CODESIGN_VERIFY_APP_FAIL",
            "STUB_CODESIGN_VERIFY_DMG_FAIL",
            "STUB_VALIDATE_APP_FAIL",
            "STUB_VALIDATE_DMG_FAIL",
            "STUB_SPCTL_APP_FAIL",
            "STUB_SPCTL_DMG_FAIL",
        ]
        for flag in gate_flags:
            with self.subTest(flag=flag):
                proc, _, _ = self._run_release({}, {flag: "1"})
                self.assertNotEqual(proc.returncode, 0)

    def test_fails_when_app_or_dmg_codesign_metadata_invalid(self):
        no_runtime = "\n".join(
            [
                "CodeDirectory v=20500 size=100 flags=0x0(none) hashes=1+2",
                f"Authority={DEV_ID}",
                "Timestamp=Dec 15, 2026 at 00:00:00",
                f"TeamIdentifier={TEAM_ID}",
            ]
        )
        proc_rt, _, _ = self._run_release({}, {"STUB_CODESIGN_META": no_runtime})
        self.assertNotEqual(proc_rt.returncode, 0)

        wrong_team = no_runtime.replace("flags=0x0(none)", "flags=0x10000(runtime)").replace(TEAM_ID, "OTHER99999")
        proc_team, _, _ = self._run_release({}, {"STUB_CODESIGN_META": wrong_team})
        self.assertNotEqual(proc_team.returncode, 0)

        dmg_no_ts = "\n".join(
            [
                "CodeDirectory v=20500 size=100 flags=0x0(none) hashes=1+2",
                f"Authority={DEV_ID}",
                f"TeamIdentifier={TEAM_ID}",
            ]
        )
        proc_dmg_ts, _, _ = self._run_release({}, {"STUB_CODESIGN_DMG_META": dmg_no_ts})
        self.assertNotEqual(proc_dmg_ts.returncode, 0)

        dmg_wrong_team = f"{dmg_no_ts}\nTimestamp=Dec 15, 2026 at 00:00:00".replace(TEAM_ID, "OTHER99999")
        proc_dmg_team, _, _ = self._run_release({}, {"STUB_CODESIGN_DMG_META": dmg_wrong_team})
        self.assertNotEqual(proc_dmg_team.returncode, 0)

    def test_release_workflow_enforces_fail_closed_macos_signing(self):
        yml = RELEASE_YML.read_text(encoding="utf-8")

        cert_run = _extract_step_run(yml, "Import Apple Developer ID certificate")
        cert_proc = subprocess.run(
            ["bash", "-euo", "pipefail", "-c", cert_run],
            env={"PATH": "/usr/bin:/bin", "MACOS_CERT_P12": "", "MACOS_CERT_PASSWORD": ""},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(cert_proc.returncode, 0)

        notary_run = _extract_step_run(yml, "Store Apple notarytool profile")
        notary_proc = subprocess.run(
            ["bash", "-euo", "pipefail", "-c", notary_run],
            env={"PATH": "/usr/bin:/bin", "APPLE_ID": "", "APPLE_TEAM_ID": "", "APPLE_APP_PASSWORD": ""},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(notary_proc.returncode, 0)

        build_step = _extract_step_block(yml, "Build and package macOS app")
        self.assertIn("APPLE_TEAM_ID: ${{ secrets.APPLE_TEAM_ID }}", build_step)
        self.assertIn("run: ./macos/release.sh", build_step)
        self.assertIn("name: macos-arm64\n          if-no-files-found: error", yml)


if __name__ == "__main__":
    unittest.main()
