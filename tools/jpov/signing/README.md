# JPOV 代码签名身份

给 JPOV 的 Windows exe 一个「本地合法身份」：签名后，跑过 `setup_jpov.exe` 的
Windows 电脑会信任发布者 **JPOV**，UAC 显示「已验证的发布者: JPOV」，
不再是「未知发布者」。

- `identities/jpov/` = JPOV 的自签名代码签名证书 + 私钥（CN=JPOV，RSA 4096，
  SHA-256，30 年有效，end-entity（CA:FALSE），EKU=codeSigning）。
- 信任范围：**只有跑过 `setup_jpov.exe` 的机器**。它把证书加进该机的
  LocalMachine「受信任的根证书颁发机构」+「受信任的发布者」。
- 它不是公共 CA 证书，没有法律背书；私钥**故意入 git**（自签名信任锚，
  不是秘密）——任何能读本仓库的人都能以 JPOV 名义签名，正式对外发布请换
  公共 CA 身份（见「换身份」）。

## 文件

| 文件 | 用途 |
|---|---|
| `identities.json` | 身份注册表：构建/签名时用 `--identity <名字>` 选 |
| `identities/jpov/jpov_codesign.crt` | PEM 证书（签名用） |
| `identities/jpov/jpov_codesign.key` | PEM 私钥（签名用，已入 git） |
| `identities/jpov/jpov_codesign.cer` | DER 证书（`setup_jpov.exe` 嵌入用） |
| `setup_jpov.c` | 一键安装程序源码 |
| `build_setup_jpov.sh` | 构建 `setup_jpov.exe`（嵌入证书 + 交叉编译 + 签名） |
| `sign_jpov.py` | 签名工具（`local_cert` 走 osslsigncode；`windows_store` 走 signtool） |
| `gen_identity.sh` | 重新生成身份（**慎用**，见末尾） |

## 一次性：让一台 Windows 电脑认识 JPOV

```bash
# 仓库根，默认身份 jpov；换身份加 --identity <名字>
./tools/jpov/signing/build_setup_jpov.sh
```

产物 `output/jpov_setup/setup_jpov.exe`（已用 JPOV 身份签名）。

拷到 Windows 双击：

1. 首次 UAC 会显示**未知发布者**——因为身份还没装，正常，点「是」。
   若被 SmartScreen 蓝框拦，点「更多信息 → 仍要运行」。
2. 弹「JPOV 身份已安装」即完成（写入本机证书存储，对所有用户生效；幂等，可重复跑）。
3. 验证：以后由 JPOV 签名的 exe，右键 → 属性 → 数字签名；或 PowerShell
   `Get-AuthenticodeSignature .\jpov_xxx.exe` → `Status: Valid`、`Subject: CN=JPOV`。

卸载（若需要）：

```bash
certutil -delstore Root <证书 SHA1 指纹>
certutil -delstore TrustedPublisher <证书 SHA1 指纹>
# 指纹可由: openssl x509 -in tools/jpov/signing/identities/jpov/jpov_codesign.crt \
#              -noout -fingerprint -sha1
```

## 构建时自动签名（身份是输入参数）

所有 `tools/jpov/build_*.sh` 和 `tools/jpov/release_demos/*/build_demo.sh`
在结尾都会把产出目录里的 `.exe`（递归）签名；目录里没有 exe（如 Linux-only
构建）就自动跳过。

- 默认身份：`jpov`。
- 换身份：`JPOV_SIGNING_IDENTITY=company ./tools/jpov/build_jpov_skylight_viewer.sh`
- 单独签已有产物：

```bash
./tools/jpov/signing/sign_jpov.py --identity jpov output/jpov_skylight_viewer
```

`identities.json` 条目字段：

- `kind=local_cert`：`display_name`、`cert_pem`、`key_pem`、`cert_der`（setup 用）、
  `timestamp_url`（空串 = 不打时间戳）。签名需要 `osslsigncode`（本仓库容器已装）。
- `kind=windows_store`：`display_name`、`sha1`（Windows 证书存储里的证书指纹）、
  `timestamp_url`。私钥在证书存储/云端 HSM 里，只能在 Windows 上用 `signtool` 签。

## 换身份（将来注册公司）

拿到真证书后在 `identities.json` 加一条，然后把 `JPOV_SIGNING_IDENTITY`
换成新名字即可，代码不用改：

```json
"company": {
  "kind": "windows_store",
  "display_name": "XX 公司",
  "sha1": "<证书 SHA1 指纹>",
  "timestamp_url": "http://timestamp.digicert.com"
}
```

- 公共 CA 证书本身被 Windows 信任，**不需要 setup exe**。
- 首次发布仍可能有 SmartScreen 蓝框（信誉要积累），但 UAC 显示的是核验过的
  公司名，不再是「未知发布者」。
- CA 给的是本地证书+私钥文件时，用 `kind=local_cert`。

## 自签名身份的限制（必读）

- 只对装过 `setup_jpov.exe` 的机器有效；别人的电脑没装 → 未知发布者。
- 换电脑要再跑一次 `setup_jpov.exe`（把它和 exe 一起拷过去）。
- 签名后 exe 改一个字节签名即失效（防篡改，正常）。
- 自签名证书 30 年有效，所以 `jpov` 身份默认**不打时间戳**（容器里也连不上
  TSA，离线也能构建）；公共 CA 身份请务必填 `timestamp_url`（证书到期后靠
  时间戳证明签名时证书有效）。
- 它只解决「发布者是谁」，不替代杀软/代码审计，也不会自动消除 SmartScreen
  对未积累信誉文件的提示。

## 重新生成身份（慎用）

```bash
./tools/jpov/signing/gen_identity.sh --force
```

会换掉证书和密钥：所有装过 setup 的机器都要重跑新 `setup_jpov.exe`，
否则新签的 exe 在那些机器上又会变回未知发布者。
