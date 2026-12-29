/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_panel.h"
#include "apiwrap.h"
#include <QtWidgets/QDialog>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMessageBox>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QSettings>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QRegularExpression>
#include <QtCore/QUuid>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>

#include "base/qthelp_regex.h"
#include "core/application.h"
#include "core/shortcuts.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "ui/controls/ton_common.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/separate_panel.h"
#include "wallet/wallet_address.h"
#include "wallet/wallet_card_stickers.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_palette.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_ton_connect.h"
#include "wallet/wallet_ton_connect_link.h"
#include "wallet/wallet_ton_connect_request.h"
#include "wallet/wallet_user_addresses.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_wallet.h"

namespace Wallet {
namespace {

[[nodiscard]] Ui::SeparatePanel *ActivePanel() {
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (!account->sessionExists()) {
			continue;
		}
		const auto panel = account->session().wallet().panel();
		if (panel && panel->isActiveWindow()) {
			return panel;
		}
	}
	return nullptr;
}

// A link amount counts Grams with a dot; a comma is refused.
[[nodiscard]] std::optional<int64> ParseLinkAmount(const QString &amount) {
	if (amount.isEmpty()) {
		return 0;
	} else if (!qthelp::regex_match(u"^\\d+(\\.\\d+)?$"_q, amount, {})) {
		return std::nullopt;
	}
	return Ui::ParseTonAmountString(amount, u"."_q);
}

[[nodiscard]] bool WalletUsable(not_null<Main::Session*> session) {
	auto &wallet = session->wallet();
	return !session->supportMode()
		&& session->appConfig().walletAvailable()
		&& (wallet.presenceCurrent() != Presence::Unavailable)
		&& !wallet.userAddresses().unavailable();
}

} // namespace

not_null<Ui::SeparatePanel*> ShowWallet(not_null<Main::Session*> session) {
	auto &wallet = session->wallet();
	wallet.tonConnect().refreshSessions();
	RefreshOwnCard(session);
	if (const auto exists = wallet.panel()) {
		const auto state = exists->windowState();
		if (state & Qt::WindowMinimized) {
			exists->setWindowState(state & ~Qt::WindowMinimized);
		}
		exists->showAndActivate();
		Core::App().registerWindowActivation(exists);
		return exists;
	}
	auto owned = std::make_unique<Ui::SeparatePanel>();
	const auto panel = owned.get();
	const auto palette = UseWindowPalette(panel);
	const auto show = Main::MakeSessionShow(panel->uiShow(), session);
	panel->setWindowFlag(Qt::WindowStaysOnTopHint, false);
	Shortcuts::Listen(panel); // Main window may be hidden to tray.
	panel->setInnerSize(st::walletPanelSize);
	rpl::single(rpl::empty) | rpl::then(
		WindowPaletteChanged(panel)
	) | rpl::on_next([=] {
		const auto scope = WindowPaletteScope(panel);
		panel->overrideTitleColor(st::windowBgOver->c);
		panel->overrideBottomBarColor(st::windowBgOver->c);
		panel->overrideBodyColor(palette->resolve(false)
			? std::make_optional(st::windowBg->c)
			: std::nullopt);
	}, panel->lifetime());
	TransactionsShownValue(
		session
	) | rpl::on_next([=](bool shown) {
		panel->setBottomBarHeight(shown ? st::walletRowsHintHeight : 0);
	}, panel->lifetime());
	panel->setMenuAllowed([=](const Ui::Menu::MenuCallback &addAction) {
		FillMenu(show, addAction);
	});

	panel->windowActiveValue(
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		session->wallet().tonConnect().refreshSessions();
	}, panel->lifetime());

	panel->closeRequests(
	) | rpl::on_next([=] {
		panel->hideGetDuration();
	}, panel->lifetime());

	panel->closeEvents(
	) | rpl::on_next([=] {
		session->wallet().setPanel(nullptr);
	}, panel->lifetime());

	wallet.setPanel(std::move(owned));
	panel->showInner(CreateContent(panel, show, palette));
	Core::App().registerWindowActivation(panel);
	return panel;
}


namespace {
class PearMoneyDialog final : public QDialog {
public:
	PearMoneyDialog(not_null<Main::Session*> session, const QString &recipient)
	: _session(base::make_weak(session))
	, _pendingKey(QStringLiteral("pending/%1").arg(qulonglong(session->uniqueId()))) {
		setAttribute(Qt::WA_DeleteOnClose);
		setWindowTitle(QStringLiteral("PearGram · Money"));
		resize(420, 560);
		auto layout = new QVBoxLayout(this);
		layout->setContentsMargins(22, 22, 22, 22);
		layout->setSpacing(12);
		_balance = new QLabel(QStringLiteral("Loading balance…"), this);
		_balance->setStyleSheet(QStringLiteral("background:#17664b;color:white;border-radius:14px;padding:24px;font-size:26px;font-weight:600;"));
		layout->addWidget(_balance);
		auto note = new QLabel(QStringLiteral("Virtual GRAM · shared with Fragment"), this);
		layout->addWidget(note);
		auto actions = new QHBoxLayout();
		auto add = new QPushButton(QStringLiteral("Add funds"), this);
		auto refresh = new QPushButton(QStringLiteral("Refresh"), this);
		actions->addWidget(add);
		actions->addWidget(refresh);
		layout->addLayout(actions);
		_recipient = new QLineEdit(recipient, this);
		_recipient->setPlaceholderText(QStringLiteral("@username or user ID"));
		layout->addWidget(_recipient);
		_amount = new QLineEdit(this);
		_amount->setPlaceholderText(QStringLiteral("GRAM (e.g. 1.5)"));
		layout->addWidget(_amount);
		_send = new QPushButton(QStringLiteral("Send GRAM"), this);
		layout->addWidget(_send);
		_status = new QLabel(this);
		_status->setTextFormat(Qt::PlainText);
		_status->setWordWrap(true);
		layout->addWidget(_status);
		layout->addWidget(new QLabel(QStringLiteral("Transfer history"), this));
		_history = new QListWidget(this);
		layout->addWidget(_history, 1);
		connect(add, &QPushButton::clicked, this, [] {
			QDesktopServices::openUrl(QUrl(QStringLiteral("https://peargram-fragment.duckdns.org/?tab=swap")));
		});
		connect(refresh, &QPushButton::clicked, this, [this] { reload(); });
		connect(_send, &QPushButton::clicked, this, [this] { resolve(); });
		auto timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this] { if (!_session.get()) close(); else reload(); });
		timer->start(5000);
		controls();
		reload();
	}
private:
	static QString format(qint64 n) {
		return QStringLiteral("%1.%2 GRAM").arg(n / 10).arg(n % 10);
	}
	QByteArray pending() const {
		return QSettings(QStringLiteral("PearGram"), QStringLiteral("VirtualMoney")).value(_pendingKey).toByteArray();
	}
	void controls() {
		const auto retry = !pending().isEmpty();
		_send->setText(retry ? QStringLiteral("Retry pending transfer") : QStringLiteral("Send GRAM"));
		_send->setEnabled(!_busy && _valid);
		_recipient->setEnabled(!_busy && !retry);
		_amount->setEnabled(!_busy && !retry);
	}
	void call(const QString &op, const QByteArray &payload, Fn<void(QJsonObject)> done) {
		const auto session = _session.get();
		if (!session) { close(); return; }
		const auto guard = QPointer<PearMoneyDialog>(this);
		const auto generation = ++_generation;
		using Flag = MTPtoncenter_performApiRequest::Flag;
		const auto flags = (payload.isEmpty() ? Flag() : Flag::f_post) | (payload.isEmpty() ? Flag() : Flag::f_payload);
		session->api().request(MTPtoncenter_PerformApiRequest(
			MTP_flags(flags), MTP_string(QStringLiteral("/peargram/v1/money/") + op),
			MTP_string(QString()), MTP_string(QString::fromUtf8(payload))
		)).done([guard, generation, done](const MTPtoncenter_ApiResponse &response) {
			if (!guard || guard->_generation != generation) return;
			++guard->_generation;
			const auto doc = QJsonDocument::fromJson(response.data().vresponse().data().vdata().v);
			done(doc.object());
		}).fail([guard, generation, done](const MTP::Error &) {
			if (!guard || guard->_generation != generation) return;
			++guard->_generation;
			done(QJsonObject());
		}).send();
		QTimer::singleShot(20000, this, [guard, generation, done] {
			if (!guard || guard->_generation != generation) return;
			++guard->_generation;
			done(QJsonObject());
		});
	}
	void reload() {
		if (_busy) return;
		_busy = true; controls();
		call(QStringLiteral("state"), {}, [this](QJsonObject v) {
			bool ok = false;
			const auto n = v.value(QStringLiteral("balance_tenths")).toString().toLongLong(&ok);
			_valid = v.value(QStringLiteral("ok")).toBool() && ok && n >= 0
				&& v.value(QStringLiteral("currency")).toString() == QStringLiteral("GRAM")
				&& v.value(QStringLiteral("mode")).toString() == QStringLiteral("virtual");
			if (!_valid) {
				_balance->setText(QStringLiteral("Balance unavailable"));
				_busy = false; controls(); return;
			}
			_user = v.value(QStringLiteral("user_id")).toString();
			_balance->setText(format(n));
			call(QStringLiteral("history"), {}, [this](QJsonObject h) {
				if (h.value(QStringLiteral("ok")).toBool() && h.value(QStringLiteral("data")).isArray()) {
					_history->clear();
					for (const auto &value : h.value(QStringLiteral("data")).toArray()) {
						const auto item = value.toObject();
						const auto outgoing = item.value(QStringLiteral("sender")).toString() == _user;
						_history->addItem((outgoing ? QStringLiteral("−") : QStringLiteral("+"))
							+ format(item.value(QStringLiteral("tenths")).toInteger())
							+ QStringLiteral(" · ") + item.value(QStringLiteral("name")).toString());
					}
				}
				_busy = false; controls();
			});
		});
	}
	void resolve() {
		if (_busy || !_valid) return;
		if (const auto old = pending(); !old.isEmpty()) { transfer(old); return; }
		const auto who = _recipient->text().trimmed();
		const auto match = QRegularExpression(QStringLiteral("^([0-9]{1,6})(?:[.,]([0-9]))?$")).match(_amount->text().trimmed());
		const auto n = match.hasMatch() ? match.captured(1).toLongLong() * 10 + match.captured(2).toLongLong() : 0;
		if (who.isEmpty() || n < 1 || n > 1000000) { _status->setText(QStringLiteral("Enter a recipient and a valid amount.")); return; }
		_busy = true; controls();
		const auto payload = QJsonDocument(QJsonObject{{QStringLiteral("username"), who}}).toJson(QJsonDocument::Compact);
		call(QStringLiteral("resolve"), payload, [this, n](QJsonObject v) {
			_busy = false; controls();
			const auto peer = v.value(QStringLiteral("data")).toObject();
			const auto id = peer.value(QStringLiteral("id")).toString();
			if (!v.value(QStringLiteral("ok")).toBool() || id.isEmpty() || id == _user) {
				_status->setText(QStringLiteral("Recipient not found.")); return;
			}
			_busy = true; controls();
			QMessageBox box(QMessageBox::Question, QStringLiteral("Confirm transfer"),
				QStringLiteral("Send %1 to %2 (@%3, ID %4)?").arg(format(n), peer.value(QStringLiteral("name")).toString(), peer.value(QStringLiteral("username")).toString(), id),
				QMessageBox::Yes | QMessageBox::No, this);
			box.setTextFormat(Qt::PlainText); box.setDefaultButton(QMessageBox::No);
			const auto guard = QPointer<PearMoneyDialog>(this);
			const auto accepted = box.exec() == QMessageBox::Yes;
			if (!guard) return;
			_busy = false; controls();
			if (!accepted) return;
			auto key = QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
			const auto raw = QJsonDocument(QJsonObject{{QStringLiteral("recipient_id"), id}, {QStringLiteral("tenths"), QJsonValue(n)}, {QStringLiteral("request_id"), key}}).toJson(QJsonDocument::Compact);
			QSettings settings(QStringLiteral("PearGram"), QStringLiteral("VirtualMoney"));
			settings.setValue(_pendingKey, raw); settings.sync();
			if (settings.status() != QSettings::NoError) { _status->setText(QStringLiteral("Could not save transfer safely.")); controls(); return; }
			transfer(raw);
		});
	}
	void transfer(const QByteArray &raw) {
		_busy = true; controls();
		call(QStringLiteral("send"), raw, [this](QJsonObject v) {
			const auto success = v.value(QStringLiteral("ok")).toBool() && v.value(QStringLiteral("data")).toObject().value(QStringLiteral("ok")).toBool();
			const auto status = v.value(QStringLiteral("status")).toInt();
			if (success || status == 400 || status == 403 || status == 409) {
				QSettings settings(QStringLiteral("PearGram"), QStringLiteral("VirtualMoney"));
				settings.remove(_pendingKey); settings.sync();
				_status->setText(success ? QStringLiteral("Transfer completed.") : v.value(QStringLiteral("data")).toObject().value(QStringLiteral("error")).toString());
				if (success) _amount->clear();
			} else {
				_status->setText(QStringLiteral("Result unknown. Retry the same pending transfer; no new debit is created."));
			}
			_busy = false; controls(); reload();
		});
	}
	base::weak_ptr<Main::Session> _session;
	QString _pendingKey, _user;
	QLabel *_balance = nullptr, *_status = nullptr;
	QLineEdit *_recipient = nullptr, *_amount = nullptr;
	QPushButton *_send = nullptr;
	QListWidget *_history = nullptr;
	bool _busy = false, _valid = false;
	int _generation = 0;
};
} // namespace

void ShowPearMoney(not_null<Main::Session*> session, const QString &recipient) {
	static QPointer<PearMoneyDialog> panel;
	if (panel) {
		panel->close();
	}
	panel = new PearMoneyDialog(session, recipient);
	panel->show();
	panel->raise();
	panel->activateWindow();
}

void CloseWallet(not_null<Main::Session*> session) {
	session->wallet().setPanel(nullptr);
}

bool CloseActiveWindow() {
	if (const auto panel = ActivePanel()) {
		panel->close();
		return true;
	}
	return false;
}

bool MinimizeActiveWindow() {
	if (const auto panel = ActivePanel()) {
		panel->setWindowState(panel->windowState() | Qt::WindowMinimized);
		return true;
	}
	return false;
}

void OpenTransferLink(
		not_null<Window::SessionController*> controller,
		const QString &url) {
	if (!TransferLinkValid(url)) {
		controller->showToast(tr::lng_wallet_send_invalid_address(tr::now));
		return;
	}
	const auto link = ParseTransferLink(url);
	if (link && TransferLinkExpired(link->expiresAt)) {
		controller->showToast(tr::lng_wallet_send_link_expired(tr::now));
		return;
	}
	const auto session = &controller->session();
	const auto panel = ShowWallet(session);
	ShowTransferLink(Main::MakeSessionShow(panel->uiShow(), session), url);
}

void OpenSendGramsLink(
		not_null<Window::SessionController*> controller,
		const QString &to,
		const QString &amount) {
	const auto amountNano = ParseLinkAmount(amount);
	if (!amountNano || (to.isEmpty() && !amount.isEmpty())) {
		controller->showToast(tr::lng_wallet_send_link_invalid(tr::now));
		return;
	}
	const auto session = &controller->session();
	const auto panel = ShowWallet(session);
	if (to.isEmpty()) {
		return;
	}
	ShowSendToLinkRecipient(
		Main::MakeSessionShow(panel->uiShow(), session),
		to,
		*amountNano);
}

void OpenAddressEntity(
		not_null<Window::SessionController*> controller,
		const QString &text) {
	const auto address = text.trimmed();
	if (!ParseAddress(address)) {
		controller->showToast(tr::lng_wallet_send_link_invalid(tr::now));
		return;
	}
	OpenSendGramsLink(controller, address, QString());
}

bool IsOldWalletBotUsername(
		not_null<Main::Session*> session,
		const QString &username) {
	const auto bot = session->appConfig().oldWalletBotUsername();
	return !bot.isEmpty() && !username.compare(bot, Qt::CaseInsensitive);
}

bool OpenWalletInsteadOfOldBot(
		not_null<Window::SessionController*> controller,
		const QString &username) {
	const auto session = &controller->session();
	if (!IsOldWalletBotUsername(session, username)
		|| !WalletUsable(session)) {
		return false;
	}
	Core::App().hideMediaView();
	ShowWallet(session);
	return true;
}

bool CanOfferSendMoney(not_null<UserData*> user) {
	const auto session = &user->session();
	return WalletUsable(session)
		&& session->wallet().userAddresses().recipientError(
			peerToUser(user->id)).isEmpty();
}

void OpenSendMoney(
		not_null<Window::SessionController*> controller,
		not_null<UserData*> user,
		Fn<void()> sent) {
	const auto session = &controller->session();
	if (&user->session() != session || !CanOfferSendMoney(user)) {
		return;
	}
	const auto weak = base::make_weak(session);
	ShowSendToUser(
		controller->uiShow(),
		user,
		std::move(sent),
		0,
		[=] {
			if (const auto strong = weak.get()) {
				ShowWallet(strong);
			}
		});
}

void OpenTonConnectLink(
		not_null<Window::SessionController*> controller,
		const TonConnectLink &link) {
	auto &tonConnect = controller->session().wallet().tonConnect();
	if (link.kind == TonConnectLinkKind::OpenPending) {
		tonConnect.requests().openPending(controller, link.clientId);
	} else if (link.kind == TonConnectLinkKind::Connect) {
		tonConnect.connect(controller, link);
	} else {
		ShowWallet(&controller->session());
	}
}

void OpenTonConnectRequest(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId) {
	controller->session().wallet().tonConnect().requests().open(
		controller,
		itemId);
}

std::shared_ptr<Main::SessionShow> TonConnectBoxShow(
		not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	if (session->wallet().panel()) {
		ShowWallet(session);
	} else {
		controller->window().activate();
	}
	return TonConnectBoxShowNoActivate(controller);
}

std::shared_ptr<Main::SessionShow> TonConnectBoxShowNoActivate(
		not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	if (const auto panel = session->wallet().panel()) {
		return Main::MakeSessionShow(panel->uiShow(), session);
	}
	return controller->uiShow();
}

std::shared_ptr<Main::SessionShow> ActiveWindowShow(
		not_null<Main::Session*> session) {
	const auto panel = session->wallet().panel();
	return (panel && panel->isActiveWindow())
		? Main::MakeSessionShow(panel->uiShow(), session)
		: nullptr;
}

} // namespace Wallet
