# DM `public/ext/third_party/` Vendored Libraries

本目录仅存放 `public/ext/` 可选扩展所需的第三方静态源码快照，全部默认不编译（由对应 `DM_EXT_*` 开关按需引入）。4 个第三方库均采用与 Apache-2.0 兼容的宽松开源协议，随 `public/ext/` 适配层一并开源（归属声明见根目录 `NOTICE`）。

| Library | Version | License | Upstream | CMake Guard | Primary Source SHA-256 |
| --- | --- | --- | --- | --- | --- |
| `llhttp` | `9.4.4` | MIT | https://github.com/nodejs/llhttp | `DM_EXT_HTTP` | `f3ef756529b7444630717fa5540d4a1c9a1256874bda823c49c5a99c37f89429` |
| `sqlite3` | `3.54.1 (amalgamation)` | Public Domain (SQLite Blessing) | https://www.sqlite.org/download.html | `DM_EXT_SQLITE` | `0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52` |
| `yyjson` | `0.13.0` | MIT | https://github.com/ibireme/yyjson | `DM_EXT_JSON` | `d2d58ef0a3b2267862dc363832c4f3185fd375aea933d5d3419d1a940d6ece2e` |
| `monocypher` | `4.x (upstream snapshot)` | CC0-1.0 OR BSD-2-Clause | https://monocypher.org/ | `DM_EXT_CRYPTO` | `02174117935699d418443c75a558a287deb06ef8cf7c1adced61d9047d2f323d` |

## File Manifest (SHA-256)

### `llhttp`
- `llhttp/LICENSE-MIT` (`1105` B): `ebca854e0134cd256d673627c20499f42577eb74bacf08b9f25b626a73c91277`
- `llhttp/include/llhttp.h` (`31469` B): `52a7011f979b31f761403c1a333bf7fc26dc70f5745d8488eed1609c92097100`
- `llhttp/src/api.c` (`13384` B): `0f8590206fe2f264db2825401b5fb856b979ee1363dc88b06f36dc9577afb941`
- `llhttp/src/http.c` (`5209` B): `a1f2b23168f8e9b5bfa464c89027d3ca259fc649ae3d7e72bfff997d1aeb5d72`
- `llhttp/src/llhttp.c` (`319064` B): `f3ef756529b7444630717fa5540d4a1c9a1256874bda823c49c5a99c37f89429`

### `sqlite3`
- `sqlite3/README.md` (`689` B): `99a0abd087556bba07e8c4beea74b5e58beb75c237905d7701b03e94deff6c36`
- `sqlite3/sqlite3.c` (`9582521` B): `0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52`
- `sqlite3/sqlite3.h` (`695729` B): `d6c84557261893439b341d2e6c35187ae3ea24fbfd843ad94616f72d89242b8c`
- `sqlite3/sqlite3ext.h` (`39547` B): `48963abfefb41ac329ef9d706acb5eadba952a99a748285c9ded6b5e0942721b`

### `yyjson`
- `yyjson/LICENSE` (`1084` B): `45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947`
- `yyjson/src/yyjson.c` (`424765` B): `d2d58ef0a3b2267862dc363832c4f3185fd375aea933d5d3419d1a940d6ece2e`
- `yyjson/src/yyjson.h` (`330896` B): `ef803cda5c06b8962face6dfa39c3284b3bcf3e73f4d7317664690cc779679ca`

### `monocypher`
- `monocypher/LICENCE.md` (`9256` B): `a5781770269d2516e52ba4863f790c10a16da4089a1e81823aee19ff1e9026b0`
- `monocypher/monocypher-ed25519.c` (`16512` B): `97d581639dfa72be08a6d57deb7d79b736be001cb416819cab196d22559d242b`
- `monocypher/monocypher-ed25519.h` (`5451` B): `3a3035181f991a158d0e1c7567258f0bae8ba0f1f23c5512b4a1db1b3c9730ce`
- `monocypher/monocypher.c` (`100273` B): `02174117935699d418443c75a558a287deb06ef8cf7c1adced61d9047d2f323d`
- `monocypher/monocypher.h` (`12177` B): `fcaf6ed771358bb4f40fba016f6518ae86ec02b1b877d2cc35ad92d3a26fd7b3`
