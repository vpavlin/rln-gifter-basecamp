#pragma once

#include "logos_module_context.h"
#include "rep_GifterBackend_source.h"

#include <memory>

// Runs as the core module rln_gifter_backend ("backend": "module"). Two jobs:
// intents_module delivers rln.gift.claim to an app's backend, never to its screen,
// so a link can reach the Gifter only through here; and a view with a module
// backend reaches nothing but that backend, so its rln_gifter_core calls pass here.
class GifterBackend : public GifterBackendSimpleSource, public LogosModuleContext {
    Q_OBJECT
public:
    explicit GifterBackend(QObject* parent = nullptr);

    ~GifterBackend() override;

    void takePendingClaim(int serial) override;
    void callCore(int id, QString method, QString argsJson) override;

    // intents_module's delivery of rln.gift.claim; the generated glue lets no one else call it.
    QString deliver(const QString& dispatch, const QString& intent,
                    const QString& paramsJson, const QString& requester);

    // The gift link inside a delivery's params, or "" when it isn't one.
    static QString giftLinkOf(const QString& paramsJson);

    // Whether the view may call this rln_gifter_core method through callCore.
    static bool isCoreMethod(const QString& method);
    // Its argument count, or -1 when the view may not call it.
    static int coreArity(const QString& method);

private:
    void answer(const QString& dispatch, bool ok, const QString& error);

};
