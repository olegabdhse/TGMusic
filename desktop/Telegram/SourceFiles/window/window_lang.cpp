/*
TG Check: the texts of TG Check in the language of Telegram (see the header).
*/
#include "window/window_lang.h"

#include "lang/lang_instance.h"

#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Window {
namespace {

// The languages of TG Check besides Russian and English: their texts are
// in the exe (Resources/tgcheck/lang/<id>.json, Russian text -> text).
[[nodiscard]] const std::vector<QString> &Languages() {
	static const auto result = std::vector<QString>{
		u"uk"_q, u"uz"_q, u"kk"_q, u"tr"_q, u"de"_q, u"pl"_q, u"es"_q,
		u"fr"_q, u"it"_q, u"pt-br"_q, u"id"_q, u"ar"_q, u"fa"_q,
	};
	return result;
}

// The language of the texts for the language of Telegram: empty for
// Russian (and Belarusian: Russian is closer than English there), one of
// Languages() when there are texts for it, "en" for all the others.
[[nodiscard]] QString LanguageId() {
	auto &instance = Lang::GetInstance();
	for (const auto &id : { instance.id(), instance.baseId() }) {
		const auto lower = id.toLower().replace('_', '-');
		if (lower.isEmpty()) {
			continue;
		} else if (lower.startsWith(u"ru"_q) || lower.startsWith(u"be"_q)) {
			return QString();
		}
		for (const auto &known : Languages()) {
			// "pt-br" as it is; "de-at", "uk-custom" by the first part.
			if (lower == known
				|| (!known.contains('-')
					&& lower.section('-', 0, 0) == known)) {
				return known;
			}
		}
		// "pt-pt" and other Portuguese: the Brazilian texts are close.
		if (lower.startsWith(u"pt"_q)) {
			return u"pt-br"_q;
		}
	}
	return u"en"_q;
}

[[nodiscard]] const base::flat_map<QString, QString> *Translations(
		const QString &language) {
	static auto cache = base::flat_map<
		QString,
		std::unique_ptr<base::flat_map<QString, QString>>>();
	if (language == u"en"_q) {
		return nullptr;
	}
	auto i = cache.find(language);
	if (i == end(cache)) {
		auto map = std::make_unique<base::flat_map<QString, QString>>();
		auto file = QFile(u":/gui/tgcheck/lang/"_q + language + u".json"_q);
		if (file.open(QIODevice::ReadOnly)) {
			const auto object = QJsonDocument::fromJson(
				file.readAll()).object();
			for (auto j = object.begin(); j != object.end(); ++j) {
				map->emplace(j.key(), j.value().toString());
			}
		}
		i = cache.emplace(language, std::move(map)).first;
	}
	return i->second->empty() ? nullptr : i->second.get();
}

[[nodiscard]] const base::flat_map<QString, QString> &English() {
	static const auto result = base::flat_map<QString, QString>{
		{ u"%1 хочет подключиться"_q, u"%1 wants to connect"_q },
		{ u"Управлять музыкой этого устройства с %1?"_q, u"Control the music of this device from %1?"_q },
		{ u"Разрешить"_q, u"Allow"_q },
		{ u"Подключено к %1"_q, u"Connected to %1"_q },
		{ u"ОК"_q, u"OK"_q },
		{ u"Слушать на устройстве"_q, u"Listen on a device"_q },
		{ u"Ищем устройства…"_q, u"Looking for devices…"_q },
		{ u"Других открытых устройств нет. Откройте TGMusic на телефоне или компьютере с этим же аккаунтом."_q, u"No other open devices. Open TGMusic on a phone or a computer with the same account."_q },
		{ u"Ждём ответа на %1…"_q, u"Waiting for %1 to answer…"_q },
		{ u"%1 отказался"_q, u"%1 declined"_q },
		{ u"Нет ответа от %1"_q, u"No answer from %1"_q },
		{ u"Включить здесь?"_q, u"Play here?"_q },
		{ u"Слушать"_q, u"Listen"_q },
		{ u"Нет"_q, u"No"_q },
		{ u"Играет на %1"_q, u"Playing on %1"_q },
		{ u"Управляет %1"_q, u"Controlled by %1"_q },
		{ u"Отключить"_q, u"Disconnect"_q },
		{ u"Забрать сюда"_q, u"Move here"_q },
		{ u"Отключиться"_q, u"Disconnect"_q },
		{ u"Связь с %1 потеряна"_q, u"Lost connection to %1"_q },
		{ u"Сначала включите песню"_q, u"Play a song first"_q },
		{ u"Открыть в приложении"_q, u"Open in the app"_q },
		{ u"Текст"_q, u"Lyrics"_q },
		{ u"Обрезать"_q, u"Trim"_q },
		{ u"Написать в черновик"_q, u"Write to the draft"_q },
		{ u"Показать ещё"_q, u"Show more"_q },
		{ u"Редактирование сообщения черновика"_q, u"Editing a message of the draft"_q },
		{ u"Перезаписать"_q, u"Record again"_q },

		{ u"Обрезка голосового"_q, u"Trim the voice message"_q },
		{ u"Чтобы перезаписать, просто запишите новое"_q, u"To record again, just record a new one"_q },
		{ u"Свернуть"_q, u"Collapse"_q },
		{ u"Такое сообщение нельзя сохранить в черновик"_q, u"This kind of message can't be kept in a draft"_q },
		{ u"Статья"_q, u"Article"_q },
		{ u"В черновике: %1 сообщ."_q, u"In the draft: %1 messages"_q },
		{ u"Новый черновик: отправленное сохранится сюда"_q, u"New draft: what you send is saved here"_q },
		{ u"Отправленное сохраняется в черновик"_q, u"What you send is saved to the draft"_q },
		{ u"Отправить всё"_q, u"Send all"_q },
		{ u"Удалить черновик"_q, u"Delete draft"_q },
		{ u"Камера недоступна"_q, u"Camera unavailable"_q },
		{ u"Стикер"_q, u"Sticker"_q },
		{ u"Очередь"_q, u"Queue"_q },
		{ u"Стоп"_q, u"Stop"_q },
		{ u"Голосовое"_q, u"Voice"_q },
		{ u"Микрофон недоступен"_q, u"Microphone unavailable"_q },
		{ u"Карта активности"_q, u"Activity map"_q },
		{ u"Когда обычно в сети и как быстро отвечает"_q, u"When usually online and how fast they reply"_q },
		{ u"меньше минуты"_q, u"less than a minute"_q },
		{ u"%1 ч"_q, u"%1 h"_q },
		{ u"Время захода скрыто: карта строится по сообщениям."_q, u"Last seen is hidden: the map is built from messages."_q },
		{ u"Время в сети запоминается, пока TGMusic открыт; карта точнее со временем."_q, u"Online time is recorded while TGMusic is open; the map gets more accurate over time."_q },
		{ u"Пока мало данных."_q, u"Not enough data yet."_q },
		{ u"Чаще всего в сети: %1"_q, u"Most often online: %1"_q },
		{ u"Отвечает в среднем через %1"_q, u"Usually replies in %1"_q },
		{ u"Сообщений учтено: %1, часов в сети: %2"_q, u"Messages counted: %1, hours online: %2"_q },
		{ u"Черновик"_q, u"Draft"_q },
		{ u"Создать черновик"_q, u"Create draft"_q },
		{ u"Черновики %1/%2"_q, u"Drafts %1/%2"_q },
		{ u"Текст черновика…"_q, u"Draft text…"_q },
		{ u"Новый черновик"_q, u"New draft"_q },
		{ u"Прикрепить"_q, u"Attach"_q },
		{ u"Сохранить"_q, u"Save"_q },
		{ u"Удалить"_q, u"Delete"_q },
		{ u"Так будет выглядеть сообщение"_q, u"This is how the message will look"_q },
		{ u"Не больше %1 черновиков в чате"_q, u"No more than %1 drafts per chat"_q },
		{ u"Черновик сохранён"_q, u"Draft saved"_q },
		{ u"Не удалось прикрепить файл"_q, u"Couldn't attach the file"_q },
		{ u"Черновик отправлен"_q, u"Draft sent"_q },
		{ u"Видео ещё готовится, подождите немного"_q, u"The video is still being prepared, wait a moment"_q },
		{ u"Далее"_q, u"Next"_q },
		{ u"Цвета приложения TGMusic: обычная гамма и тёмная."_q, u"The colors of the TGMusic app: regular and dark."_q },
		{ u"Тёмная"_q, u"Dark"_q },
		{ u"Тема TGMusic"_q, u"TGMusic theme"_q },
		{ u"Выбрана ✓"_q, u"Selected ✓"_q },
		{ u"Другая"_q, u"Other"_q },
		{ u"Управление"_q, u"Controls"_q },
		{ u"Скорость прокрутки"_q, u"Scroll speed"_q },
		{ u"Насколько далеко прокручивает одно движение колеса мыши или тачпада. Действует на все списки, чаты и окна приложения, 100% — как в Telegram."_q, u"How far one move of the mouse wheel or the touchpad scrolls. Works for all the lists, chats and windows of the app, 100% is as in Telegram."_q },
		{ u"Плавность прокрутки"_q, u"Scroll smoothness"_q },
		{ u"Выкл."_q, u"Off"_q },
		{ u"Шаг колеса мыши не прыгает сразу, а плавно доезжает: чем больше, тем мягче и дольше. Тачпад и так плавный, его это не меняет."_q, u"A step of the mouse wheel does not jump at once, it glides: the more, the softer and longer. The touchpad is smooth by itself, this does not change it."_q },
		{ u"Статус «в сети» не отправляется никогда, пока режим включён."_q, u"The «online» status is never sent while the mode is on."_q },
		{ u"Сообщения уходят через %1 секунд, файлы и видео — через %2: их публикует сам сервер, обычная отправка показала бы вас в сети."_q, u"Messages go after %1 seconds, files and videos after %2: the server publishes them itself, a usual send would show you online."_q },
		{ u"Смотреть истории незаметно"_q, u"View stories unseen"_q },
		{ u"Плеер музыки в островке"_q, u"Music player in the island"_q },
		{ u"Отправлять отложенно"_q, u"Send with a delay"_q },
		{ u"Островок при сворачивании"_q, u"Island when minimized"_q },
		{ u"Островок появляется, когда окно свёрнуто или вы в другом приложении: последние 4 чата, где вы писали, быстрый ответ и музыка."_q, u"The island appears when the window is minimized or you are in another app: the last 4 chats you wrote to, a quick reply and the music."_q },
		{ u"Островок"_q, u"Island"_q },
		{ u"Обычная"_q, u"Regular"_q },
		{ u"Не показывать «печатает»"_q, u"Don't show «typing»"_q },
		{ u"Не отмечать прочитанным"_q, u"Don't mark as read"_q },
		{ u"Не отмечать прослушанными голосовые"_q, u"Don't mark voice messages as listened"_q },
		{ u"Открыть на GitHub"_q, u"Open on GitHub"_q },
		{ u"Что нового в TGMusic %1"_q, u"What's new in TGMusic %1"_q },
		{ u"Тот же туннель, только для Telegram: остальной компьютер работает как обычно."_q, u"The same tunnel, for Telegram only: the rest of the computer works as usual."_q },
		{ u"Весь компьютер через свой туннель (VLESS + Reality): браузеры, приложения и Telegram. Для блокировок выглядит как обычный HTTPS."_q, u"The whole computer through your own tunnel (VLESS + Reality): browsers, apps and Telegram. Looks like plain HTTPS to blocking."_q },
		{ u"  Слушать"_q, u"  Listen"_q },
		{ u" Назад"_q, u" Back"_q },
		{ u" Слушать"_q, u" Listen"_q },
		{ u"%1 мин"_q, u"%1 min"_q },
		{ u"%1 мс"_q, u"%1 ms"_q },
		{ u"%1 ч %2 мин"_q, u"%1 h %2 min"_q },
		{ u"+  Добавить плейлист"_q, u"+  Add playlist"_q },
		{ u"MTProxy или SOCKS5 из списка Telegram."_q, u"MTProxy or SOCKS5 from the Telegram list."_q },
		{ u"TGMusic %1 загружен — обновится при следующем запуске."_q, u"TGMusic %1 is downloaded — it will update on the next start."_q },
		{ u"VPN для всего компьютера (браузеры и приложения)"_q, u"VPN for the whole computer (browsers and apps)"_q },
		{ u"VPN-режим"_q, u"VPN mode"_q },
		{ u"VPN-режим включён для Telegram"_q, u"VPN mode is on for Telegram"_q },
		{ u"VPN-режим включён для всего компьютера"_q, u"VPN mode is on for the whole computer"_q },
		{ u"«%1» добавлен"_q, u"«%1» added"_q },
		{ u"«%1» не нашлась в Telegram"_q, u"«%1» was not found in Telegram"_q },
		{ u"Подбор пока пуст — послушайте что-нибудь"_q, u"No picks yet — listen to something first"_q },
		{ u"Архив"_q, u"Archive"_q },
		{ u"Б"_q, u"B"_q },
		{ u"Без прокси и туннеля."_q, u"Without a proxy or a tunnel."_q },
		{ u"Больше не показывать"_q, u"Don't show again"_q },
		{ u"В Telegram"_q, u"In Telegram"_q },
		{ u"В плейлисте не нашлось песен. Он должен быть открытым."_q, u"No songs found in the playlist. It must be public."_q },
		{ u"В этой сборке нет встроенного прокси"_q, u"This build has no built-in proxy"_q },
		{ u"В этом чате удалённых сообщений нет. TGMusic сохраняет сообщения, которые удалили при открытом приложении."_q, u"No deleted messages in this chat. TGMusic keeps messages deleted while the app is running."_q },
		{ u"Вечер"_q, u"Evening"_q },
		{ u"Все"_q, u"All"_q },
		{ u"Все сообщения будут отправляться отложенно: текст, стикеры и голосовые — через %1 секунд, файлы и видео — через %2 секунд."_q, u"All messages will be sent with a delay: text, stickers and voice messages after %1 seconds, files and videos after %2 seconds."_q },
		{ u"Вставьте ссылку или список песен."_q, u"Paste a link or a list of songs."_q },
		{ u"Встроенный прокси"_q, u"Built-in proxy"_q },
		{ u"Вы"_q, u"You"_q },
		{ u"Вы слушали"_q, u"You listened"_q },
		{ u"Выберите чат, чтобы начать общение"_q, u"Select a chat to start messaging"_q },
		{ u"Выйти из аккаунта"_q, u"Log out"_q },
		{ u"Готово"_q, u"Done"_q },
		{ u"День"_q, u"Day"_q },
		{ u"День рождения"_q, u"Birthday"_q },
		{ u"Для вас"_q, u"For you"_q },
		{ u"До правки "_q, u"Before the edit "_q },
		{ u"Добавить"_q, u"Add"_q },
		{ u"Добавить плейлист"_q, u"Add playlist"_q },
		{ u"Загружаем плейлист…"_q, u"Loading the playlist…"_q },
		{ u"Загрузка %1 · %2%"_q, u"Downloading %1 · %2%"_q },
		{ u"Открыть TGMusic"_q, u"Open TGMusic"_q },
		{ u"Выйти из TGMusic"_q, u"Quit TGMusic"_q },
		{ u"Обновление установлено"_q, u"Update installed"_q },
		{ u"Перезапустить"_q, u"Restart"_q },
		{ u"Скачать TGMusic %1"_q, u"Download TGMusic %1"_q },
		{ u"Скачать обновление TGMusic %1"_q, u"Download the TGMusic %1 update"_q },
		{ u"TGMusic %1 загружен и установлен. Перезапустите приложение, чтобы начать работу в новой версии."_q, u"TGMusic %1 is downloaded and installed. Restart the app to start using the new version."_q },
		{ u"Загрузка…"_q, u"Loading…"_q },
		{ u"Закрыть"_q, u"Close"_q },
		{ u"Для оплаты VPN и прокси"_q, u"For paying for VPN and proxy"_q },
		{ u"VPN и прокси не оплачены"_q, u"VPN and proxy are not paid"_q },
		{ u"Оплатить"_q, u"Pay"_q },
		{ u"VPN и прокси"_q, u"VPN and proxy"_q },
		{ u"С этого адреса сегодня уже входили через VPN. Оплатите доступ в боте — %1 в месяц, до 3 устройств."_q, u"This address has already signed in through the VPN today. Pay for the access in the bot — %1 a month, up to 3 devices."_q },
		{ u"Доступ к VPN и прокси закончился. Оплатите его в боте — %1 в месяц, до 3 устройств."_q, u"The access to VPN and proxy has ended. Pay for it in the bot — %1 a month, up to 3 devices."_q },
		{ u"Пробный период VPN и прокси заканчивается %1. Дальше — %2 в месяц, до 3 устройств."_q, u"The VPN and proxy trial ends %1. Then — %2 a month, up to 3 devices."_q },
		{ u"Оплаченный доступ к VPN и прокси заканчивается %1. Продлите его, чтобы соединение не прервалось."_q, u"The paid access to VPN and proxy ends %1. Renew it to stay connected."_q },
		{ u"VPN и прокси: пробный период, осталось %1"_q, u"VPN and proxy: trial, %1 left"_q },
		{ u"VPN и прокси оплачены · следующая оплата %1"_q, u"VPN and proxy are paid · next payment %1"_q },
		{ u"VPN и прокси: бесплатно"_q, u"VPN and proxy: free"_q },
		{ u"Отсканируйте код телефоном: откроется бот, оплатите в нём доступ — %1 в месяц, до 3 устройств. После оплаты TGMusic подключится сам."_q, u"Scan the code with your phone: the bot opens, pay for the access there — %1 a month, up to 3 devices. TGMusic connects by itself after the payment."_q },
		{ u"Открыть бота"_q, u"Open the bot"_q },
		{ u"Оплатить VPN"_q, u"Pay for VPN"_q },
		{ u"Здесь пока нет чатов"_q, u"No chats here yet"_q },
		{ u"Здесь появятся песни, которые вы слушали"_q, u"Songs you listened to will appear here"_q },
		{ u"Из списка"_q, u"From a list"_q },
		{ u"Избранное"_q, u"Favorites"_q },
		{ u"Имя пользователя"_q, u"Username"_q },
		{ u"Информация"_q, u"Info"_q },
		{ u"Исполнитель, песня…"_q, u"Artist, song…"_q },
		{ u"Истории"_q, u"Stories"_q },
		{ u"История правок"_q, u"Edit history"_q },
		{ u"Ищем песни в ваших чатах…"_q, u"Looking for songs in your chats…"_q },
		{ u"Ищем…"_q, u"Searching…"_q },
		{ u"К"_q, u"K"_q },
		{ u"КАНАЛ"_q, u"CHANNEL"_q },
		{ u"Каждый день новые из вашей музыки и добавленные плейлисты"_q, u"New every day from your music and added playlists"_q },
		{ u"Канал"_q, u"Channel"_q },
		{ u"Канал · "_q, u"Channel · "_q },
		{ u"Любимые"_q, u"Favorites"_q },
		{ u"М"_q, u"M"_q },
		{ u"МИКС"_q, u"MIX"_q },
		{ u"Поп"_q, u"Pop"_q },
		{ u"Хип-хоп"_q, u"Hip-hop"_q },
		{ u"Рок"_q, u"Rock"_q },
		{ u"Танцевальная"_q, u"Dance"_q },
		{ u"Электронная"_q, u"Electronic"_q },
		{ u"В ваших чатах пока нет музыки"_q, u"No music in your chats yet"_q },
		{ u"Меню"_q, u"Menu"_q },
		{ u"Микс %1"_q, u"Mix %1"_q },
		{ u"Миксы"_q, u"Mixes"_q },
		{ u"Можно продать"_q, u"Can be sold"_q },
		{ u"Мой плейлист · %1 %2"_q, u"My playlist · %1 %2"_q },
		{ u"Мой профиль"_q, u"My profile"_q },
		{ u"Музыка"_q, u"Music"_q },
		{ u"Новости"_q, u"News"_q },
		{ u"Музыка вашего профиля — сердечко в плеере добавляет сюда"_q, u"Your profile music — the heart in the player adds songs here"_q },
		{ u"Музыкальные боты"_q, u"Music bots"_q },
		{ u"Наверх: список чатов или плеер"_q, u"To the top: the chat list or the player"_q },
		{ u"Нажмите сердечко в плеере — песня появится здесь и в профиле"_q, u"Tap the heart in the player — the song will appear here and in your profile"_q },
		{ u"Найти песню…"_q, u"Find a song…"_q },
		{ u"Напрямую"_q, u"Direct"_q },
		{ u"Настроение дня"_q, u"Mood of the day"_q },
		{ u"Настройки"_q, u"Settings"_q },
		{ u"Начните слушать музыку, чтобы мы могли подобрать треки для вас"_q, u"Start listening to music so we can pick tracks for you"_q },
		{ u"Не нашлось ни одной песни: нужна ссылка или строки «Исполнитель — Название»."_q, u"No songs found: a link or lines «Artist — Title» are needed."_q },
		{ u"Не удалось обновить · повторить"_q, u"Update failed · retry"_q },
		{ u"Нет историй"_q, u"No stories"_q },
		{ u"Ничего не играет"_q, u"Nothing is playing"_q },
		{ u"Ничего не нашлось"_q, u"Nothing found"_q },
		{ u"Новые"_q, u"Newest"_q },
		{ u"Ночь"_q, u"Night"_q },
		{ u"О себе"_q, u"Bio"_q },
		{ u"Обычные"_q, u"Regular"_q },
		{ u"Ответить…"_q, u"Reply…"_q },
		{ u"Открыть чат"_q, u"Open chat"_q },
		{ u"Отмена"_q, u"Cancel"_q },
		{ u"+ Добавить трек"_q, u"+ Add track"_q },
		{ u"Добавить трек"_q, u"Add track"_q },
		{ u"Название песни («Исполнитель — Название») или ссылка на трек Spotify, Яндекс Музыки, Deezer или YouTube."_q, u"Song name («Artist — Title») or a link to a track on Spotify, Yandex Music, Deezer or YouTube."_q },
		{ u"Название или ссылка"_q, u"Name or link"_q },
		{ u"Введите название песни или вставьте ссылку."_q, u"Enter a song name or paste a link."_q },
		{ u"Ищем песню…"_q, u"Looking for the song…"_q },
		{ u"Эти песни уже есть в плейлисте"_q, u"These songs are already in the playlist"_q },
		{ u"Добавлено: %1"_q, u"Added: %1"_q },
		{ u"Добавлено песен: %1"_q, u"Songs added: %1"_q },
		{ u"VPN и прокси: подключение…"_q, u"VPN and proxy: connecting…"_q },
		{ u"В подписке уже %1 устройства. Отвяжите одно в боте, чтобы добавить новое."_q, u"The subscription already has %1 devices. Unbind one in the bot to add a new one."_q },
		{ u"В подписке уже %1 устройства. Пусть владелец отвяжет одно в боте."_q, u"The subscription already has %1 devices. Ask its owner to unbind one in the bot."_q },
		{ u"В подписке уже 3 устройства. Отвяжите одно в боте, чтобы добавить новое."_q, u"The subscription already has 3 devices. Unbind one in the bot to add a new one."_q },
		{ u"В подписке уже 3 устройства. Пусть владелец отвяжет одно в боте."_q, u"The subscription already has 3 devices. Ask its owner to unbind one in the bot."_q },
		{ u"Версия приложения"_q, u"App version"_q },
		{ u"Копировать"_q, u"Copy"_q },
		{ u"Не удалось проверить обновление"_q, u"Could not check for an update"_q },
		{ u"Не удалось связаться с сервером, попробуйте позже."_q, u"Could not reach the server, try again later."_q },
		{ u"Обновление уже загружается"_q, u"The update is already downloading"_q },
		{ u"Обычная ширина"_q, u"Normal width"_q },
		{ u"Откройте эту ссылку в TGMusic на устройстве, которое нужно подключить. Ссылка работает сутки и один раз."_q, u"Open this link in TGMusic on the device to connect. The link works for a day and once."_q },
		{ u"Поделиться"_q, u"Share"_q },
		{ u"Подключить"_q, u"Connect"_q },
		{ u"Подключить это устройство к подписке по приглашению?"_q, u"Connect this device to the subscription by the invite?"_q },
		{ u"Пока из ваших чатов — подбор подстроится, когда начнёте слушать"_q, u"From your chats for now — the picks adapt once you start listening"_q },
		{ u"Пригласить устройство"_q, u"Invite a device"_q },
		{ u"Пригласить устройство можно только из оплаченной подписки."_q, u"A device can be invited only from a paid subscription."_q },
		{ u"Приглашение недействительно: оно уже использовано или прошли сутки."_q, u"The invite is not valid: it was already used or a day has passed."_q },
		{ u"Проверить обновление"_q, u"Check for update"_q },
		{ u"Проверяю обновление…"_q, u"Checking for an update…"_q },
		{ u"Ссылка скопирована"_q, u"Link copied"_q },
		{ u"Текст песни"_q, u"Lyrics"_q },
		{ u"Установлена последняя версия"_q, u"The latest version is installed"_q },
		{ u"Устройство подключено к подписке."_q, u"The device is connected to the subscription."_q },
		{ u"Это устройство — последнее в своей оплаченной подписке, перенести его нельзя."_q, u"This device is the last one of its paid subscription, it cannot be moved."_q },
		{ u"подключение…"_q, u"connecting…"_q },
		{ u"Подписка этого устройства оплачена с другого аккаунта Telegram. Её можно продлить и отсюда: устройство останется в ней."_q, u"The subscription of this device is paid from another Telegram account. You can also renew it from here: the device stays in it."_q },
		{ u"Продлить ту подписку"_q, u"Renew that subscription"_q },
		{ u"Если продолжить с этого аккаунта, устройство перейдёт в его подписку, а прежняя останется без него."_q, u"If you continue with this account, the device moves to its subscription, and the old one stays without it."_q },
		{ u"Продолжить с этого аккаунта"_q, u"Continue with this account"_q },
		{ u"Включить"_q, u"Turn on"_q },
		{ u"Отправить"_q, u"Send"_q },
		{ u"Отпустите — блок встанет наверх"_q, u"Release — the block goes to the top"_q },
		{ u"Обычный размер"_q, u"Normal size"_q },
		{ u"Ищем песню в Telegram…"_q, u"Looking for the song in Telegram…"_q },
		{ u"«%1» добавлена в вашу музыку"_q, u"«%1» is added to your music"_q },
		{ u"Сделать минималистичным"_q, u"Make it minimal"_q },
		{ u"Закрыть островок"_q, u"Close the island"_q },
		{ u"Музыка с компьютера"_q, u"Music from the computer"_q },
		{ u"%1 · на компьютере"_q, u"%1 · on the computer"_q },
		{ u"ПЛЕЙЛИСТ"_q, u"PLAYLIST"_q },
		{ u"ПОДБОРКА ДНЯ"_q, u"DAILY PICK"_q },
		{ u"Перезапустить: TGMusic %1"_q, u"Restart: TGMusic %1"_q },
		{ u"Перемешать"_q, u"Shuffle"_q },
		{ u"Перетащите блоки на места · список чатов и плеер можно вынести наверх и вернуть обратно"_q, u"Drag the blocks into place · the chat list and the player can go to the top and back"_q },
		{ u"Песни из Telegram — подбор по тому, что вы слушаете"_q, u"Songs from Telegram — picked by what you listen to"_q },
		{ u"Песни из ваших чатов"_q, u"Songs from your chats"_q },
		{ u"Пинг: %1 мс"_q, u"Ping: %1 ms"_q },
		{ u"Пинг: измеряется…"_q, u"Ping: measuring…"_q },
		{ u"Пинг: нет ответа"_q, u"Ping: no answer"_q },
		{ u"Пинг: нет ответа · подключение…"_q, u"Ping: no answer · connecting…"_q },
		{ u"Плейлист"_q, u"Playlist"_q },
		{ u"Плейлисты"_q, u"Playlists"_q },
		{ u"Площадка не ответила. Проверьте ссылку: плейлист должен быть открытым."_q, u"The service did not answer. Check the link: the playlist must be public."_q },
		{ u"По последним песням"_q, u"By your recent songs"_q },
		{ u"Подарки"_q, u"Gifts"_q },
		{ u"Подарков пока нет"_q, u"No gifts yet"_q },
		{ u"Подарок"_q, u"Gift"_q },
		{ u"Подбираем…"_q, u"Picking…"_q },
		{ u"Подключение"_q, u"Connection"_q },
		{ u"Подключено напрямую — без прокси"_q, u"Connected directly — without a proxy"_q },
		{ u"Подключено через встроенный прокси"_q, u"Connected via the built-in proxy"_q },
		{ u"Поиск чатов"_q, u"Search chats"_q },
		{ u"Поиск: название, отправитель, номер…"_q, u"Search: name, sender, number…"_q },
		{ u"Полные песни из ваших чатов и каналов"_q, u"Full songs from your chats and channels"_q },
		{ u"Полные песни через ботов Telegram — до пяти от каждого"_q, u"Full songs via Telegram bots — up to five from each"_q },
		{ u"Понятно"_q, u"Got it"_q },
		{ u"Последнее, что присылали в чаты и каналы"_q, u"The latest sent to chats and channels"_q },
		{ u"Последняя версия · %1"_q, u"Latest version · %1"_q },
		{ u"Проверить обновления"_q, u"Check for updates"_q },
		{ u"У вас последняя версия TGMusic %1"_q, u"You have the latest TGMusic %1"_q },
		{ u"Доступна TGMusic %1"_q, u"TGMusic %1 is available"_q },
		{ u"Не удалось проверить обновления"_q, u"Could not check for updates"_q },
		{ u"Волна"_q, u"Wave"_q },
		{ u"Чарт"_q, u"Chart"_q },
		{ u"Самое популярное сейчас"_q, u"Most popular now"_q },
		{ u"Подборка под ваш вкус, оживает под музыку"_q, u"Picked for your taste, alive with the music"_q },
		{ u"Проверка обновлений…"_q, u"Checking for updates…"_q },
		{ u"Продажа: %1"_q, u"Sale: %1"_q },
		{ u"Прокси TGMusic: ничего настраивать не нужно."_q, u"The TGMusic proxy: nothing to set up."_q },
		{ u"Профиль"_q, u"Profile"_q },
		{ u"Режим призрака"_q, u"Ghost mode"_q },
		{ u"Режим призрака · Ctrl+G"_q, u"Ghost mode · Ctrl+G"_q },
		{ u"Режим призрака включён"_q, u"Ghost mode is on"_q },
		{ u"Режим призрака выключен"_q, u"Ghost mode is off"_q },
		{ u"Свой прокси"_q, u"Own proxy"_q },
		{ u"Свой туннель (VLESS + Reality): для блокировок выглядит как обычный HTTPS. Работает там, где режут Telegram и прокси."_q, u"Own tunnel (VLESS + Reality): looks like plain HTTPS to blocking. Works where Telegram and proxies are cut."_q },
		{ u"Сейчас"_q, u"Now"_q },
		{ u"Сейчас напрямую — без прокси"_q, u"Now direct — without a proxy"_q },
		{ u"Сейчас через VPN-режим"_q, u"Now via VPN mode"_q },
		{ u"Сейчас через встроенный прокси"_q, u"Now via the built-in proxy"_q },
		{ u"Сейчас через свой прокси"_q, u"Now via your own proxy"_q },
		{ u"Скрытые"_q, u"Hidden"_q },
		{ u"Слушают в чатах"_q, u"Playing in chats"_q },
		{ u"Соединение напрямую"_q, u"Direct connection"_q },
		{ u"Соединение через прокси"_q, u"Connection via proxy"_q },
		{ u"Список чатов"_q, u"Chat list"_q },
		{ u"Ссылка или список песен"_q, u"Link or list of songs"_q },
		{ u"Ссылка на открытый плейлист Spotify, Яндекс Музыки, Deezer или YouTube — или список песен: «Исполнитель — Название», по одной в строке."_q, u"A link to a public Spotify, Yandex Music, Deezer or YouTube playlist — or a list of songs: «Artist — Title», one per line."_q },
		{ u"Старые"_q, u"Oldest"_q },
		{ u"Такие ссылки пока не поддерживаются: Spotify, Яндекс Музыка, Deezer и YouTube."_q, u"Such links are not supported yet: Spotify, Yandex Music, Deezer and YouTube are."_q },
		{ u"Те самые песни, что уже играли"_q, u"The very songs that already played"_q },
		{ u"Телефон"_q, u"Phone"_q },
		{ u"Туннель не запустился, подключение не изменено"_q, u"The tunnel did not start, the connection is unchanged"_q },
		{ u"Убрать"_q, u"Remove"_q },
		{ u"Удалённые сообщения"_q, u"Deleted messages"_q },
		{ u"Уникальные"_q, u"Unique"_q },
		{ u"Утро"_q, u"Morning"_q },
		{ u"Цена: %1"_q, u"Price: %1"_q },
		{ u"Ценные"_q, u"Valuable"_q },
		{ u"ЧАТ"_q, u"CHAT"_q },
		{ u"Чат"_q, u"Chat"_q },
		{ u"Чат · "_q, u"Chat · "_q },
		{ u"Чаты"_q, u"Chats"_q },
		{ u"Что присылают в ваши чаты и каналы"_q, u"What is sent to your chats and channels"_q },
		{ u"Чтобы отключить эту функцию, перейдите в Настройки → Режим призрака."_q, u"To turn this off, go to Settings → Ghost mode."_q },
		{ u"Эта площадка не показывает плейлисты без входа. Скопируйте песни списком: «Исполнитель — Название», по одной в строке."_q, u"This service doesn't show playlists without signing in. Copy the songs as a list: «Artist — Title», one per line."_q },
		{ u"Яндекс Музыка"_q, u"Yandex Music"_q },
		{ u"авг."_q, u"Aug"_q },
		{ u"августа"_q, u"August"_q },
		{ u"апр."_q, u"Apr"_q },
		{ u"апреля"_q, u"April"_q },
		{ u"в сети"_q, u"online"_q },
		{ u"год"_q, u"year"_q },
		{ u"года"_q, u"years"_q },
		{ u"дек."_q, u"Dec"_q },
		{ u"декабря"_q, u"December"_q },
		{ u"звёзд"_q, u"stars"_q },
		{ u"июл."_q, u"Jul"_q },
		{ u"июля"_q, u"July"_q },
		{ u"июн."_q, u"Jun"_q },
		{ u"июня"_q, u"June"_q },
		{ u"лет"_q, u"years"_q },
		{ u"мар."_q, u"Mar"_q },
		{ u"марта"_q, u"March"_q },
		{ u"мая"_q, u"May"_q },
		{ u"нет"_q, u"none"_q },
		{ u"нояб."_q, u"Nov"_q },
		{ u"ноября"_q, u"November"_q },
		{ u"окт."_q, u"Oct"_q },
		{ u"октября"_q, u"October"_q },
		{ u"песен"_q, u"songs"_q },
		{ u"песни"_q, u"songs"_q },
		{ u"песня"_q, u"song"_q },
		{ u"подарка"_q, u"gifts"_q },
		{ u"подарков"_q, u"gifts"_q },
		{ u"подарок"_q, u"gift"_q },
		{ u"появится, когда откроется"_q, u"appears when it opens"_q },
		{ u"режим призрака"_q, u"ghost mode"_q },
		{ u"призрак вкл"_q, u"ghost on"_q },
		{ u"призрак выкл"_q, u"ghost off"_q },
		{ u"сент."_q, u"Sep"_q },
		{ u"сентября"_q, u"September"_q },
		{ u"удалено"_q, u"deleted"_q },
		{ u"удалено "_q, u"deleted "_q },
		{ u"удалено, "_q, u"deleted, "_q },
		{ u"февр."_q, u"Feb"_q },
		{ u"февраля"_q, u"February"_q },
		{ u"янв."_q, u"Jan"_q },
		{ u"января"_q, u"January"_q },
		{ u"Все песни · %1"_q, u"All songs · %1"_q },
		{ u"Используйте при стабильном подключении."_q, u"Use with a stable connection."_q },
	};
	return result;
}

} // namespace

QString Tr(const QString &russian) {
	const auto language = LanguageId();
	if (language.isEmpty()) {
		return russian;
	}
	if (const auto map = Translations(language)) {
		const auto i = map->find(russian);
		if (i != end(*map) && !i->second.isEmpty()) {
			return i->second;
		}
	}
	const auto &map = English();
	const auto i = map.find(russian);
	return (i != end(map)) ? i->second : russian;
}

} // namespace Window
