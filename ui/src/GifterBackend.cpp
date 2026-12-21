#include "GifterBackend.h"

#include "logos_sdk.h"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QHash>
#include <QStringList>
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
    return coreArity(method) >= 0;
}

// Exactly what the view calls, with its argument count: the backend is no general route
// into the core. -1 = not allowed.
int GifterBackend::coreArity(const QString& method)
{
    static const QHash<QString, int> arity = {
        {QStringLiteral("status"), 0}, {QStringLiteral("startServing"), 1}, {QStringLiteral("setPaused"), 1},
        {QStringLiteral("setPublicAddr"), 1}, {QStringLiteral("createGift"), 3}, {QStringLiteral("listGifts"), 0},
        {QStringLiteral("revokeGift"), 1}, {QStringLiteral("removeGift"), 1}, {QStringLiteral("refreshWallet"), 0},
        {QStringLiteral("redeem"), 1}, {QStringLiteral("mintOpen"), 1}, {QStringLiteral("buy"), 3},
        {QStringLiteral("orderPay"), 2}, {QStringLiteral("orderCancel"), 1}, {QStringLiteral("lezAccounts"), 0},
        {QStringLiteral("tokenList"), 0}, {QStringLiteral("tokenExport"), 1}, {QStringLiteral("tokenShare"), 1},
        {QStringLiteral("tokenSwap"), 1}, {QStringLiteral("tokenRefund"), 2},
    };
    return arity.value(method, -1);
}

void GifterBackend::callCore(int id, QString method, QString argsJson)
{
    const QJsonDocument doc = QJsonDocument::fromJson(argsJson.toUtf8());
    QStringList a;
    bool ok = isContextReady() && isCoreMethod(method) && (argsJson.isEmpty() || doc.isArray());
    for (const QJsonValue& v : doc.array()) {
        if (!v.isString()) { ok = false; break; }
        a << v.toString();
    }
    if (ok && a.size() != coreArity(method)) ok = false;
    if (!ok) {
        qWarning().noquote() << "rln_gifter: refused a core call to" << method.left(40);
        QMetaObject::invokeMethod(this, [this, id] { emit coreReplied(id, QString()); }, Qt::QueuedConnection);
        return;
    }
    // The generated client for rln_gifter_core, a declared dependency of this app (its LIDL
    // comes from the core flake input), so Basecamp grants this backend the calls.
    QPointer<GifterBackend> self(this);
    auto done = [self, id, method](logos::AsyncResult<QString> r) {
        if (!self) return;
        if (!r.ok())
            qWarning().noquote() << "rln_gifter: rln_gifter_core." << method << "failed:"
                                 << QString::fromStdString(r.error.code + " " + r.error.message).left(160);
        emit self->coreReplied(id, r.ok() ? r.value : QString());
    };
    auto& core = modules().rln_gifter_core;
    const Timeout t(kCoreCallMs);
    if (method == QLatin1String("status")) core.statusAsyncResult(done, t);
    else if (method == QLatin1String("startServing")) core.startServingAsyncResult(a[0], done, t);
    else if (method == QLatin1String("setPaused")) core.setPausedAsyncResult(a[0], done, t);
    else if (method == QLatin1String("setPublicAddr")) core.setPublicAddrAsyncResult(a[0], done, t);
    else if (method == QLatin1String("createGift")) core.createGiftAsyncResult(a[0], a[1], a[2], done, t);
    else if (method == QLatin1String("listGifts")) core.listGiftsAsyncResult(done, t);
    else if (method == QLatin1String("revokeGift")) core.revokeGiftAsyncResult(a[0], done, t);
    else if (method == QLatin1String("removeGift")) core.removeGiftAsyncResult(a[0], done, t);
    else if (method == QLatin1String("refreshWallet")) core.refreshWalletAsyncResult(done, t);
    else if (method == QLatin1String("redeem")) core.redeemAsyncResult(a[0], done, t);
    else if (method == QLatin1String("mintOpen")) core.mintOpenAsyncResult(a[0], done, t);
    else if (method == QLatin1String("buy")) core.buyAsyncResult(a[0], a[1], a[2], done, t);
    else if (method == QLatin1String("orderPay")) core.orderPayAsyncResult(a[0], a[1], done, t);
    else if (method == QLatin1String("orderCancel")) core.orderCancelAsyncResult(a[0], done, t);
    else if (method == QLatin1String("lezAccounts")) core.lezAccountsAsyncResult(done, t);
    else if (method == QLatin1String("tokenList")) core.tokenListAsyncResult(done, t);
    else if (method == QLatin1String("tokenExport")) core.tokenExportAsyncResult(a[0], done, t);
    else if (method == QLatin1String("tokenShare")) core.tokenShareAsyncResult(a[0], done, t);
    else if (method == QLatin1String("tokenSwap")) core.tokenSwapAsyncResult(a[0], done, t);
    else if (method == QLatin1String("tokenRefund")) core.tokenRefundAsyncResult(a[0], a[1], done, t);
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
