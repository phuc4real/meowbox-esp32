# Trang web cấu hình MeowBox

Giao diện web chạy ngay trên loa (`http://meowbox-xxxx.local`). Viết bằng HTML + CSS + JS thuần, không framework,
không CDN. Font tự host trong `assets/fonts/` (chỉ tải font của theme đang dùng). `build.py` đóng tất cả thành một file
`components/webui/web.pack` **nhúng trong app firmware**, nên web luôn cập nhật cùng firmware (OTA có rollback);
firmware phục vụ bằng `esp_http_server`.

| File | Nội dung |
|---|---|
| `src/index.html`, `src/app.css`, `src/app.js` | ứng dụng một trang, route bằng hash (`#/radio`, `#/look`…) |
| `src/pages.js` | less used pages (alarms, weather, appearance, Meow Coding, notifications, PC, system), loaded by `app.js` the first time one opens, so the first page load stays under budget |
| `src/lang/vi.json`, `src/lang/en.json` | mọi chuỗi giao diện, mỗi ngôn ngữ một file, cùng bộ khoá |
| `src/theme/<id>.css` | chi tiết riêng của từng theme, chỉ tải file của theme đang dùng |
| `assets/fonts/`, `assets/themes/*.png` | font (sinh bởi `tools/fonts/gen_theme_fonts.py`) và ảnh xem trước theme |
| `src/themes.css` | biến CSS của 4 theme, **sinh bởi** `python tools/gen_themes.py` (chạy trong `firmware/`), không sửa tay |
| `themes.json` | danh sách theme cho mock (`GET /api/themes`), cũng sinh bởi `gen_themes.py` |
| `API.md` | hợp đồng REST mà firmware phải làm đúng (endpoint, JSON, quy tắc đăng nhập) |
| `mock_server.py` | loa giả bằng Python (chỉ stdlib), làm đúng `API.md`, giữ trạng thái trong RAM |
| `test_api.py` | test hợp đồng: chạy mock, gọi mọi endpoint, kiểm tra mọi đường `/api/...` trong `app.js` đều có |
| `build.py` | rút gọn nhẹ, gắn hash vào tên file, gzip, đóng thành `components/webui/web.pack`, in kích thước |

## Chạy thử trên máy tính

```sh
python mock_server.py            # http://localhost:8080, đăng nhập meowbox / m3owb0x2026
python mock_server.py --no-auth  # bỏ qua đăng nhập khi đang sửa giao diện
python mock_server.py --theme zen --no-screenshot   # bắt đầu với theme Zen, /api/screenshot trả 404
python mock_server.py --dist     # phục vụ bản đã build (web.pack) y như firmware: tên có hash, ETag/304, cache
python test_api.py               # test API, phải ra "ALL PASSED"
node audit.mjs                   # sau build.py: 4 theme × 2 cỡ × mọi trang, so chức năng giữa các theme, ảnh vào screens/
node --check src/app.js          # kiểm tra cú pháp JS
```

Mở trên điện thoại cùng mạng: `http://<IP máy tính>:8080`. Tìm đài (Radio Browser) và tìm thành phố
(open-meteo) được gọi thẳng từ trình duyệt nên cần có internet.

## Build cho firmware

```sh
python build.py        # ghi firmware/components/webui/web.pack (rồi build lại firmware: idf.py build)
python build.py --dist out/   # thêm: ghi các file đã build ra out/ để xem
```

- Mọi file trừ `index.html`, font và ảnh xem trước có hash trong tên (`app.1be53fe1.js`). `index.html` được viết lại
  để trỏ tới tên có hash và có thêm `window.MB` (ngôn ngữ/theme → tên file); `window.mbP()` trong `index.html`
  dùng bảng này, chạy từ `src/` (không có bảng) thì dùng tên thường.
- Firmware gửi file có hash với `Cache-Control: public, max-age=31536000, immutable`, font và ảnh `max-age=604800`,
  `index.html` `no-cache`. Mọi file có `ETag`; `If-None-Match` khớp thì trả `304` (xem "Static files" trong `API.md`).
- Ngân sách: bản gzip của lần tải đầu (`index.html` + `themes.css` + `app.css` + `app.js` + một file ngôn ngữ + một
  file theme) ≤ 30 KB, `build.py` báo lỗi nếu vượt. Font và ảnh xem trước tải riêng. `pages.js` is not part of the
  first load either, and neither are the strings only it uses: the build splits each `lang/<code>.json` into the keys
  named in `app.js` / `index.html` (loaded with the page) and the rest, `lang/<code>-p.json` (listed in `MB.q`, loaded
  with `pages.js` and again on a language switch). 22.8 KB in 0.3.4 after the split (25.4 KB in 0.3.3).
- `build.py` adds a Content-Security-Policy `<meta>` to `index.html`: scripts only from the speaker (the inline one by
  its hash), `connect-src` only the speaker, Radio Browser and open-meteo. The firmware adds `X-Content-Type-Options:
  nosniff` and `Referrer-Policy: no-referrer`. The outside hosts are the `'https://…/'` URLs found in `app.js`, so a
  URL called from `pages.js` must also appear in `app.js`; `index.html` may hold only one inline `<script>`.

## Theme

- `data-theme` trên `<html>` lấy từ `display.theme` của loa (`GET /api/theme` trước khi đăng nhập, `GET /api/config/display` sau đó);
  lưu tạm trong `localStorage` để trang mở ra đúng theme ngay. Tuỳ chọn "Trang web: luôn Swiss" chỉ lưu trong trình duyệt.
- `app.css` chỉ dùng biến của `themes.css` (biến của cả 4 theme, luôn tải: trang Giao diện dùng để vẽ ô xem trước);
  phần riêng của từng theme nằm trong `theme/<id>.css`, `index.html` tải file của theme đang dùng, `setTheme()` đổi file.
  Theme chỉ đổi cách trông, không đổi bố cục.
- Ảnh chụp kiểm tra giao diện (390 px và 1280 px) để trong `screens/` (không commit).

## Ghi chú

- Ngôn ngữ trang web mặc định tiếng Việt, nút `EN`/`VI` trên thanh trên cùng (lưu trong trình duyệt).
  Mọi chuỗi nằm trong `src/lang/<mã>.json`; trang chỉ tải file của ngôn ngữ đang chọn (`index.html` bắt đầu tải
  song song với `app.js`). Chuỗi có biến viết `{n}`, gọi `t('durM',{n:5})`. Thêm ngôn ngữ = thêm một file với đủ
  khoá như `vi.json` (`test_api.py` kiểm tra hai file cùng bộ khoá và mọi khoá `t('…')` trong code đều có).
  A key is put with the page or with `pages.js` by whether its name appears as a word in `app.js` / `index.html`, so
  write every key out in full somewhere in the file that uses it (`t(o)` with `o` from a literal is fine; a key built
  by joining strings, `t('n'+x)`, would be missing until `pages.js` loads).
  Ngôn ngữ trên màn loa chỉnh riêng ở trang Hiển thị.
- Không dùng `alert()`/`confirm()`: mọi hộp thoại là modal trong trang.
- While the speaker still uses its first password (random per speaker since 0.3.3, shown on its System tile), the
  page shows only the change-password form after login; the API answers `403 def_pw` to everything else until it is
  changed. The mock uses the fixed `m3owb0x2026` instead.
- Tên thành phố từ open-meteo đôi khi dùng chữ `Ð` (U+00D0); trang web đổi sang `Đ` (U+0110) cho khớp font trên loa.
