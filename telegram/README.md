# Каталог `telegram`

Здесь лежит документация и фронтенд примера Telegram Mini App.

* `telegram_guide_ru.pdf` — подробное руководство на русском языке (сборка ботов, API-клиент, клавиатуры,
  long polling, webhook, файлы, Telegram Mini Apps, тесты и примеры).
* `telegram_guide_ru.html` — исходник руководства, из которого собирается PDF.
* `mini_app/` — фронтенд примера Mini App (`index.html`, `app.js`, `styles.css`), который раздаёт
  `examples/telegram_mini_app.cpp`. Backend использует `mini_app::with_user` и `mini_app::serve`, а бот — хелперы
  `ctx.send_mini_app_button` и `set_mini_app_menu`.

Упрощённый слой API (Args-структуры, файлы, роутер/middleware, диалоги, l10n, `awaitable`, `sync`, публичный
mock Bot API) описан в разделах 19–28 руководства, а эфемерные экраны с исчезающими inline-кнопками
(`screen_session_manager`, `telegram/screen_session.hpp`) — в разделе 29; пример — `examples/telegram_simplified_bot.cpp`
(`./build/example_telegram_simplified_bot --demo`).

Сборка PDF заново (Google Chrome / Chromium):

```sh
"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" \
  --headless=new --disable-gpu --no-pdf-header-footer \
  --print-to-pdf="$PWD/telegram/telegram_guide_ru.pdf" \
  "file://$PWD/telegram/telegram_guide_ru.html"
```

Запуск примера Mini App без сети (самопроверка) и с ботом:

```sh
./build/example_telegram_mini_app --demo
./build/example_telegram_simplified_bot --demo
TELEGRAM_BOT_TOKEN="123456:ABC..." MINI_APP_URL="https://example.org" \
  ./build/example_telegram_mini_app --assets telegram/mini_app
```

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
