#!/usr/bin/env python3
"""签名 JPOV 的 Windows exe。

身份定义在 tools/jpov/signing/identities.json：
  kind=local_cert    —— 证书 + 私钥文件（如仓库里的自签名 JPOV 身份），用 osslsigncode 签名；
  kind=windows_store —— 证书装在 Windows 证书存储里（如将来公司 CA 的云端 HSM 证书），
                        用 signtool /sha1 签名，只能在 Windows 上跑。

用法（cwd 任意）：
    ./tools/jpov/signing/sign_jpov.py [--identity jpov] <exe 或目录> ...

目录会递归查找 *.exe；目录里没有 exe 时直接跳过（Linux-only 构建也安全）。
签完就地替换原文件，并立即验证签名。

默认身份取仓库内 tools/jpov/signing/default_identity（目前为 jpov）。
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

SIGNING_DIR = Path(__file__).resolve().parent
TIMEOUT_SECONDS = 120


def default_identity() -> str:
    path = SIGNING_DIR / "default_identity"
    if not path.is_file():
        sys.exit(f"缺少默认身份文件: {path}")
    name = path.read_text(encoding="utf-8").strip()
    if not name:
        sys.exit(f"默认身份文件为空: {path}")
    return name


def load_identity(name: str) -> dict:
    registry = json.loads((SIGNING_DIR / "identities.json").read_text(encoding="utf-8"))
    if name not in registry:
        sys.exit(f"未知签名身份: {name}（可选: {', '.join(sorted(registry))}）")
    return registry[name]


def collect_exes(paths: list) -> list:
    exes = []
    for raw in paths:
        path = Path(raw)
        if path.is_dir():
            exes.extend(sorted(p for p in path.rglob("*.exe") if p.is_file()))
        elif path.is_file():
            exes.append(path)
        else:
            sys.exit(f"路径不存在: {raw}")
    return exes


def run(cmd: list, what: str) -> None:
    try:
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=TIMEOUT_SECONDS)
    except FileNotFoundError:
        sys.exit(f"{what} 找不到可执行文件: {cmd[0]}")
    except subprocess.TimeoutExpired:
        sys.exit(f"{what} 超时（>{TIMEOUT_SECONDS}s）: {' '.join(cmd)}")
    if result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        sys.exit(f"{what} 失败（退出码 {result.returncode}）")


def sign_local_cert(identity: dict, exe: Path) -> None:
    osslsigncode = shutil.which("osslsigncode")
    if osslsigncode is None:
        sys.exit("local_cert 身份需要 osslsigncode（Linux 容器已装）；"
                 "Windows 上请安装 osslsigncode，或改用 windows_store 身份")
    cert = SIGNING_DIR / identity["cert_pem"]
    key = SIGNING_DIR / identity["key_pem"]
    for path in (cert, key):
        if not path.is_file():
            sys.exit(f"身份文件缺失: {path}")
    signed = exe.with_name(exe.name + ".signed.tmp")
    signed.unlink(missing_ok=True)
    try:
        cmd = [
            osslsigncode, "sign",
            "-h", "sha256",
            "-certs", str(cert),
            "-key", str(key),
            "-n", identity["display_name"],
            "-in", str(exe),
            "-out", str(signed),
        ]
        if identity.get("timestamp_url"):
            cmd += ["-ts", identity["timestamp_url"]]
        run(cmd, f"签名 {exe}")
        run([osslsigncode, "verify", "-in", str(signed), "-CAfile", str(cert)], f"验证 {exe}")
        os.replace(signed, exe)
    finally:
        signed.unlink(missing_ok=True)


def sign_windows_store(identity: dict, exe: Path) -> None:
    signtool = shutil.which("signtool") or shutil.which("signtool.exe")
    if signtool is None:
        sys.exit("windows_store 身份需要 Windows 上的 signtool.exe")
    cmd = [
        signtool, "sign",
        "/sha1", identity["sha1"],
        "/fd", "SHA256",
        "/d", identity["display_name"],
    ]
    if identity.get("timestamp_url"):
        cmd += ["/tr", identity["timestamp_url"], "/td", "SHA256"]
    cmd.append(str(exe))
    run(cmd, f"签名 {exe}")
    run([signtool, "verify", "/pa", "/v", str(exe)], f"验证 {exe}")


def main() -> None:
    parser = argparse.ArgumentParser(description="签名 JPOV Windows exe")
    parser.add_argument("--identity", default=None,
                        help="identities.json 里的身份名（默认取 signing/default_identity）")
    parser.add_argument("paths", nargs="+", help="exe 文件或目录（目录递归找 *.exe）")
    args = parser.parse_args()

    identity = load_identity(args.identity or default_identity())
    exes = collect_exes(args.paths)
    if not exes:
        print(f"没有 .exe 需要签名（{', '.join(args.paths)}），跳过")
        return

    if identity["kind"] == "local_cert":
        signer = sign_local_cert
    elif identity["kind"] == "windows_store":
        signer = sign_windows_store
    else:
        sys.exit(f"未知身份类型: {identity['kind']}（支持 local_cert / windows_store）")
    for exe in exes:
        signer(identity, exe)
        print(f"已签名: {exe}（身份: {args.identity}）")


if __name__ == "__main__":
    main()
