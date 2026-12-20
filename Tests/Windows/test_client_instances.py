"""Exercise the Release client on Windows, with a private copy of its data."""
import os
import shutil
import subprocess
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path
from unittest import skipUnless


@skipUnless(os.name == "nt", "Requires the Windows Release client")
def test_client_instances():
    root = Path(__file__).resolve().parents[2]
    output = root / "Artifacts/HKClientRuntime/measurements"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as directory, ExitStack() as clients:
        work = Path(directory)
        shutil.copy2(root / "x64/Release/HKClient.exe", work)
        settings = work / "Data/Settings"
        settings.mkdir(parents=True)
        for source in (root / "Data/Settings").glob("*.hksettings"):
            shutil.copy2(source, settings)
        for asset in (root / "Data").iterdir():
            if asset.is_dir() and asset.name != "Settings":
                shutil.copytree(asset, work / "Data" / asset.name)

        def stop(process):
            if process.poll() is None:
                process.kill()
            process.wait(timeout=10)

        def launch(*arguments):
            startup = subprocess.STARTUPINFO()
            startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
            startup.wShowWindow = subprocess.SW_HIDE
            process = subprocess.Popen([work / "HKClient.exe", *arguments], cwd=work, startupinfo=startup)
            clients.callback(stop, process)
            return process

        guests = [launch("--guest"), launch("--review-session", "--window-tile=3/4"),
                  launch("--review-session", "--window-tile=4/4")]
        time.sleep(3)
        assert all(guest.poll() is None for guest in guests)
        assert not list(settings.rglob("*.hkprofile*"))

        contenders = [launch(), launch()]
        deadline = time.monotonic() + 10
        while all(p.poll() is None for p in contenders) and time.monotonic() < deadline:
            time.sleep(0.05)
        main, = [p for p in contenders if p.poll() is None]
        assert all(p.returncode in (0, None) for p in contenders)
        assert launch("--profile-slot=other").wait(timeout=10) == 0
        assert launch("--review-session", "--window-tile=1/4").wait(timeout=10) == 0
        assert launch("--guest", "--profile-slot=other").wait(timeout=10) != 0
        profile = settings / "ClientProfile.hkprofile"
        deadline = time.monotonic() + 10
        while not profile.exists() and main.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        assert list(settings.rglob("*.hkprofile")) == [profile]
        saved = profile.read_bytes()

        stop(main)
        replacement = launch()
        time.sleep(3)
        assert replacement.poll() is None and all(guest.poll() is None for guest in guests)
        assert launch().wait(timeout=10) == 0
        assert profile.read_bytes() == saved


if __name__ == "__main__":
    test_client_instances()
    print("PASS: main singleton, concurrent guests, isolated profiles and restart after termination.")
