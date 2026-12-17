/*
 * Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
 * SPDX-License-Identifier: MIT
 *
 * Demo frontend of the Telegram Mini App example (examples/telegram_mini_app.cpp).
 * Handles the Telegram.WebApp bridge (theme, MainButton, sendData), sends X-Telegram-Init-Data
 * with every fetch and renders the profile and the feedback form/list.
 */
(() => {
    'use strict';

    // Telegram.WebApp is absent when the page is opened in a regular browser (a read-only demo mode)

    const tg = window.Telegram && window.Telegram.WebApp ? window.Telegram.WebApp : null;
    const state = {
        initData: '',
        rating: 5,
        user: null,
    };

    const elements = {
        loading: document.getElementById('user-loading'),
        error: document.getElementById('user-error'),
        info: document.getElementById('user-info'),
        name: document.getElementById('user-name'),
        username: document.getElementById('user-username'),
        id: document.getElementById('user-id'),
        language: document.getElementById('user-language'),
        startParam: document.getElementById('user-start-param'),
        form: document.getElementById('feedback-form'),
        text: document.getElementById('feedback-text'),
        rating: document.getElementById('rating'),
        sendButton: document.getElementById('send-button'),
        sendDataButton: document.getElementById('send-data-button'),
        status: document.getElementById('feedback-status'),
        list: document.getElementById('feedback-list'),
        envNote: document.getElementById('env-note'),
    };

    // Copies the Telegram theme colors into the CSS variables declared in styles.css
    function applyTheme() {
        if (!tg || !tg.themeParams) return;
        const params = tg.themeParams;
        const root = document.documentElement;
        const mapping = {
            bg_color: '--tg-theme-bg-color',
            text_color: '--tg-theme-text-color',
            hint_color: '--tg-theme-hint-color',
            button_color: '--tg-theme-button-color',
            button_text_color: '--tg-theme-button-text-color',
            secondary_bg_color: '--tg-theme-secondary-bg-color',
            link_color: '--tg-theme-link-color',
            destructive_text_color: '--tg-theme-destructive-text-color',
            section_bg_color: '--tg-theme-section-bg-color',
            section_header_text_color: '--tg-theme-section-header-text-color',
        };
        for (const [key, cssVariable] of Object.entries(mapping)) {
            if (params[key]) root.style.setProperty(cssVariable, params[key]);
        }
    }

    // Shows a status line under the feedback form (kind: '', 'ok' or 'fail')
    function setStatus(text, kind = '') {
        elements.status.textContent = text;
        elements.status.className = 'status' + (kind ? ' ' + kind : '');
    }

    // JSON request helper: attaches initData, parses the {ok, ...} answer and throws on errors
    async function api(path, options = {}) {
        const headers = Object.assign({}, options.headers || {});
        if (state.initData) headers['X-Telegram-Init-Data'] = state.initData;
        if (options.body) headers['Content-Type'] = 'application/json';
        const response = await fetch(path, {
            method: options.method || 'GET',
            headers,
            body: options.body ? JSON.stringify(options.body) : undefined,
        });
        let payload = null;
        try {
            payload = await response.json();
        } catch (error) {
            payload = { ok: false, description: 'Сервер вернул не JSON' };
        }
        if (!response.ok || (payload && payload.ok === false)) {
            throw new Error((payload && payload.description) || ('HTTP ' + response.status));
        }
        return payload;
    }

    // Fills the profile card and enables the buttons after a successful initData check
    function renderUser(data) {
        state.user = data.user;
        elements.name.textContent = [data.user.first_name, data.user.last_name].filter(Boolean).join(' ');
        elements.username.textContent = data.user.username ? '@' + data.user.username : '—';
        elements.id.textContent = String(data.user.id);
        elements.language.textContent = data.user.language_code || '—';
        elements.startParam.textContent = data.start_param || '—';
        elements.loading.classList.add('hidden');
        elements.info.classList.remove('hidden');
        elements.sendButton.disabled = false;
        elements.sendDataButton.disabled = false;
    }

    // Loads the current user (GET /api/me) and then the feedback list
    async function loadMe() {
        try {
            const data = await api('/api/me');
            renderUser(data);
            await loadFeedback();
        } catch (error) {
            elements.loading.classList.add('hidden');
            elements.error.textContent = 'Не удалось проверить initData: ' + error.message;
            elements.error.classList.remove('hidden');
        }
    }

    // Loads the saved feedback items (GET /api/feedback); failures are ignored (secondary data)
    async function loadFeedback() {
        try {
            const data = await api('/api/feedback');
            const items = data.items || [];
            elements.list.replaceChildren();
            if (items.length === 0) {
                const empty = document.createElement('li');
                empty.className = 'muted';
                empty.textContent = 'Пока пусто.';
                elements.list.appendChild(empty);
                return;
            }
            for (const item of items.slice().reverse()) {
                const li = document.createElement('li');
                const meta = document.createElement('span');
                meta.className = 'meta';
                meta.textContent = (item.author || 'Пользователь') + ' · ' + '★'.repeat(item.rating || 0);
                const body = document.createElement('span');
                body.textContent = item.text;
                li.appendChild(meta);
                li.appendChild(body);
                elements.list.appendChild(li);
            }
        } catch (error) {
            // The list is secondary: keep the form usable when it fails
        }
    }

    // Sends the feedback form (POST /api/feedback) and reloads the list
    async function submitFeedback() {
        const text = elements.text.value.trim();
        if (!text) {
            setStatus('Напишите пару слов перед отправкой.', 'fail');
            return;
        }
        setStatus('Отправляем…');
        elements.sendButton.disabled = true;
        try {
            const data = await api('/api/feedback', {
                method: 'POST',
                body: { text, rating: state.rating },
            });
            setStatus('Спасибо! Отзыв сохранён (всего: ' + data.count + ').', 'ok');
            elements.text.value = '';
            await loadFeedback();
        } catch (error) {
            setStatus('Ошибка: ' + error.message, 'fail');
        } finally {
            elements.sendButton.disabled = false;
        }
    }

    // Star rating: 1..5, the selected stars are highlighted
    function initRating() {
        elements.rating.addEventListener('click', (event) => {
            const button = event.target.closest('.star');
            if (!button) return;
            state.rating = Number(button.dataset.value);
            for (const star of elements.rating.querySelectorAll('.star')) {
                star.classList.toggle('selected', Number(star.dataset.value) <= state.rating);
            }
        });
    }

    // Initializes Telegram.WebApp, applies the theme and loads the profile when initData is present
    function initTelegram() {
        if (!tg) {
            elements.loading.classList.add('hidden');
            elements.error.textContent = 'Откройте приложение через Telegram: без initData сервер не примет запрос.';
            elements.error.classList.remove('hidden');
            elements.envNote.textContent = 'браузерная демонстрация';
            return;
        }
        tg.ready();
        tg.expand();
        applyTheme();
        state.initData = tg.initData || '';
        if (tg.themeParams && tg.themeParams.secondary_bg_color) {
            document.body.style.background = tg.themeParams.secondary_bg_color;
        }
        elements.envNote.textContent = tg.platform ? 'platform: ' + tg.platform : '';
        if (!state.initData) {
            elements.loading.classList.add('hidden');
            elements.error.textContent = 'Telegram не передал initData (откройте Mini App по кнопке бота).';
            elements.error.classList.remove('hidden');
            return;
        }
        loadMe();

        if (tg.MainButton) {
            tg.MainButton.setText('Отправить отзыв');
            tg.MainButton.onClick(submitFeedback);
            tg.MainButton.show();
        }
    }

    elements.form.addEventListener('submit', (event) => {
        event.preventDefault();
        submitFeedback();
    });

    elements.sendDataButton.addEventListener('click', () => {
        if (!tg || typeof tg.sendData !== 'function') {
            setStatus('sendData доступен только внутри Telegram.', 'fail');
            return;
        }
        const payload = JSON.stringify({ action: 'ping', at: new Date().toISOString() });
        tg.sendData(payload);
        setStatus('Данные отправлены боту как сообщение web_app_data.', 'ok');
    });

    initRating();
    initTelegram();
})();
