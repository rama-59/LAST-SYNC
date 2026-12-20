#!/usr/bin/env python3
"""Run a test binary with an isolated directory as its only argument."""
import subprocess
import sys
import tempfile


def main():
    # 子プロセス終了まで一時ディレクトリを保持し、失敗もCTestへ伝える。
    with tempfile.TemporaryDirectory() as temporary_directory:
        subprocess.run([sys.argv[1], temporary_directory], check=True)


if __name__ == '__main__':
    main()
