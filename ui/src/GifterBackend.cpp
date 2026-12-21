#include "GifterBackend.h"

#include "logos_sdk.h"
#include "logos_lp_client.h"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QRegularExpression>

namespace {
const QString kClaimIntent = QStringLiteral("rln.gift.claim");
// Under intents_module's 20 s wait for a provider's answer.
constexpr int kAnswerMs = 5000;
// A gift or mint-token link is a few hundred characters; anything far longer isn't one.
constexpr int kMaxLink = 4096;
// The view's own wait for a core call (callVia) is 30 s too.
constexpr int kCoreCallMs = 30000;
} // namespace

GifterBackend::GifterBackend(QObject* parent)
    : GifterBackendSimpleSource(parent)
{
}

GifterBackend::~GifterBackend() = default;

bool GifterBackend::isCoreMethod(const QString& method)
{
    // Exactly what the view calls: the backend is no general route into the core.
    static const QSet<QString> methods = {
        QStringLiteral("status"), QStringLiteral("startServing"), QStringLiteral("setPaused"),
        QStringLiteral("setPublicAddr"), QStringLiteral("createGift"), QStringLiteral("listGifts"),
        QStringLiteral("revokeGift"), QStringLiteral("removeGift"), QStringLiteral("refreshWallet"),
        QStringLiteral("redeem"), QStringLiteral("mintOpen"), QStringLiteral("buy"),
        QStringLiteral("orderPay"), QStringLiteral("orderCancel"), QStringLiteral("lezAccounts"),
        QStringLiteral("tokenList"), QStringLiteral("tokenExport"), QStringLiteral("tokenShare"),
        QStringLiteral("tokenSwap"), QStringLiteral("tokenRefund"),
    };
    return methods.contains(method);
}

void GifterBackend::callCore(int id, QString method, QString argsJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(argsJson.toUtf8());
    nlohmann::json args = nlohmann::json::array();
    bool ok = isCoreMethod(method) && (argsJson.isEmpty() || doc.isArray());
    for (const QJsonValue& v : doc.array()) {
        if (!v.isString()) { ok = false; break; }
        args.push_back(v.toString().toStdString());
    }
    if (!ok) {
        qWarning().noquote() << "rln_gifter: refused a core call to" << method.left(40);
        QMetaObject::invokeMethod(this, [this, id] { emit coreReplied(id, QString()); }, Qt::QueuedConnection);
        return;
    }
    if (!m_core) m_core = std::make_unique<logos::LpClient>("rln_gifter_core", "rln_gifter_backend");
    // The callback may come on another thread: the reply goes out on this one.
    QPointer<GifterBackend> self(this);
    m_core->invokeAsync(method.toStdString(), args, [self, id](nlohmann::json r) {
        const QString result = r.is_string() ? QString::fromStdString(r.get<std::string>())
                             : r.is_null()   ? QString()
                                             : QString::fromStdString(r.dump());
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, id, result] { if (self) emit self->coreReplied(id, result); },
                                  Qt::QueuedConnection);
    }, kCoreCallMs);
}

QString GifterBackend::giftLinkOf(const QString& paramsJson)
{
    if (paramsJson.size() > kMaxLink * 2) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(paramsJson.toUtf8());
    if (!doc.isObject()) return {};
    const QJsonValue v = doc.object().value(QStringLiteral("link"));
    if (!v.isString()) return {};
    const QString link = v.toString().trimmed();
    // The two link kinds the Claim tab redeems, in their own grammar: printable ASCII,
    // no spaces, so nothing odd reaches the view or the log.
    static const QRegularExpression grammar(QStringLiteral(
        "^logos-rln-(?:gift|token):1\\?[A-Za-z0-9_.~%&=:/+-]+$"));
    if (link.size() > kMaxLink || !grammar.match(link).hasMatch()) return {};
    return link;
}

// The link is the whole request: the view claims it, and the person watches that happen in
// the Claim tab. So the answer goes back at once: "started", not the membership, which takes
// minutes and may need the person.
QString GifterBackend::deliver(const QString& dispatch, const QString& intent,
                               const QString& paramsJson, const QString&)
{
    if (intent != kClaimIntent || !isContextReady()) return QStringLiteral("{\"ok\":false}");
    const QString link = giftLinkOf(paramsJson);
    if (link.isEmpty()) {
        qWarning().noquote() << "rln_gifter: an rln.gift.claim carried no gift link";
        QMetaObject::invokeMethod(this, [this, dispatch] { answer(dispatch, false, QStringLiteral("bad_request")); },
                                  Qt::QueuedConnection);
        return QStringLiteral("{\"ok\":true}");
    }
    setPendingClaim(link);
    setClaimSerial(claimSerial() + 1);
    qInfo().noquote() << "rln_gifter: a gift link arrived through rln.gift.claim, serial" << claimSerial();
    QMetaObject::invokeMethod(this, [this, dispatch] { answer(dispatch, true, QString()); },
                              Qt::QueuedConnection);
    return QStringLiteral("{\"ok\":true}");
}

void GifterBackend::takePendingClaim(int serial)
{
    // Only the delivery the view saw: one that came in meanwhile stays for it.
    if (serial == claimSerial()) setPendingClaim(QString());
}

void GifterBackend::answer(const QString& dispatch, bool ok, const QString& error)
{
    const QString data = ok ? QStringLiteral("{\"started\":true}") : QStringLiteral("{}");
    modules().bind_intents(QStringLiteral("intents_module"))
        .respondAsyncResult(dispatch, ok, data, error,
                            [dispatch](logos::AsyncResult<QString> r) {
            if (!r.ok())
                qWarning().noquote() << "rln_gifter: answering" << kClaimIntent << dispatch << "failed";
        }, Timeout(kAnswerMs));
}
