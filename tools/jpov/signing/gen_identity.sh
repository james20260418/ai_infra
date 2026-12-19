#!/usr/bin/env bash
# =============================================================================
# gen_identity.sh — 生成 JPOV 自签名代码签名身份（证书 + 私钥 + DER 证书）
#
# 产物（identities/<name>/）：
#   jpov_codesign.key   PEM 私钥（RSA 4096，未加密；**故意入 git**，见 README）
#   jpov_codesign.crt   PEM 自签名证书（Subject: CN=JPOV，30 年有效）
#   jpov_codesign.cer   DER 证书（setup_jpov.exe 嵌入用）
#
# ⚠️ 重新生成会换掉身份：所有装过 setup_jpov.exe 的电脑都要重新装一次，
#    否则新签的 exe 在那台机器上会退回「未知发布者」。
#    仓库里的 identities/jpov/ 就是要长期使用的身份，正常不需要跑本脚本。
#
# 用法：
#   ./tools/jpov/signing/gen_identity.sh --force [--name jpov] [--days 10950]
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
NAME="jpov"
DAYS=10950
FORCE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --force) FORCE=1; shift ;;
        --name) NAME="$2"; shift 2 ;;
        --days) DAYS="$2"; shift 2 ;;
        -h|--help) sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

OUT_DIR="$SCRIPT_DIR/identities/$NAME"
if [[ -e "$OUT_DIR/jpov_codesign.crt" && "$FORCE" -ne 1 ]]; then
    echo "错误: $OUT_DIR 已有证书；要重新生成请加 --force（会换掉身份，已装过的机器需重装）" >&2
    exit 2
fi
mkdir -p "$OUT_DIR"

# CN=JPOV 是 Windows 显示的发布者名。
# CA:FALSE（end-entity）：Windows「受信任的发布者」存储只接受 end-entity 证书；
# KeyUsage digitalSignature + EKU codeSigning：只用于代码签名。
# 自签名 + 放进「受信任的根证书颁发机构」即可让证书链终止于此、被信任。
openssl req -x509 -newkey rsa:4096 -sha256 -days "$DAYS" -nodes \
    -keyout "$OUT_DIR/jpov_codesign.key" \
    -out "$OUT_DIR/jpov_codesign.crt" \
    -subj "/CN=JPOV" \
    -addext "basicConstraints=critical,CA:FALSE" \
    -addext "keyUsage=critical,digitalSignature" \
    -addext "extendedKeyUsage=codeSigning" \
    -addext "subjectKeyIdentifier=hash" 2>&1 | sed 's/^/  /'

openssl x509 -in "$OUT_DIR/jpov_codesign.crt" -outform DER -out "$OUT_DIR/jpov_codesign.cer"
chmod 600 "$OUT_DIR/jpov_codesign.key"

echo "OK: 身份已生成到 $OUT_DIR"
openssl x509 -in "$OUT_DIR/jpov_codesign.crt" -noout -subject -dates -ext basicConstraints,keyUsage,extendedKeyUsage
