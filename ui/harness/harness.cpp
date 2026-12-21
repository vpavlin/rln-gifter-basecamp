// Offscreen render of Main.qml with a `logos` bridge that forwards every call to a REAL
// bubble_core running under logosctl (session "bubble", via ~/port-0.3/ctl.sh). Drives a scripted
// tour and writes screenshots. Not a layout oracle for Basecamp's bundled design system.
#include <QGuiApplication>
#include <QQuickView>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QProcess>
#include <QJSValue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QImage>
#include <QMouseEvent>
#define QT_GUI_LIB 1
#include <QtTest/QTest>
#include <QWindow>
#include <QFile>
#include <QUrl>

// Stand-in for Basecamp's SandboxImages (SANDBOX_IMAGES=1): takes a data URL, hands back a source.
// Basecamp keeps the pictures in memory; here they go to a temp file. Counts what it was given.
class SandboxImagesMock : public QObject {
  Q_OBJECT
  Q_PROPERTY(int given MEMBER given)
public:
  int given = 0;
  Q_INVOKABLE QString sourceFor(const QString& dataUrl) {
    int comma = dataUrl.indexOf(',');
    if (!dataUrl.startsWith("data:image/") || comma < 0) return "";
    QByteArray bytes = QByteArray::fromBase64(dataUrl.mid(comma + 1).toLatin1());
    QString path = QString("/tmp/claude-1000/sbimg-%1.img").arg(++given);
    QFile f(path); if (!f.open(QIODevice::WriteOnly)) return "";
    f.write(bytes); f.close();
    return QUrl::fromLocalFile(path).toString();
  }
  Q_INVOKABLE void release(const QString&) {}
};

class Bridge : public QObject {
  Q_OBJECT
public:
  // Basecamp's intent surface: a test raises intentRequested, the view answers with respond.
  Q_INVOKABLE void respond(const QString& id, bool ok, const QVariant& data, const QString& error) {
    fprintf(stderr, "RESPOND %s ok=%d error=%s data=%s\n", qPrintable(id), ok, qPrintable(error), qPrintable(QJsonDocument::fromVariant(data).toJson(QJsonDocument::Compact)));
  }
signals:
  void intentRequested(const QString& requestId, const QString& intent, const QVariant& params, const QString& requesterName);
public:
  QString ctl;
  QWindow* win = nullptr;
  // A mouse drag in window coordinates, in a few steps, as a person would (for the Reframe boxes).
  // QTest sends proper events: timestamps, the held button on moves.
  Q_INVOKABLE void drag(double x0, double y0, double x1, double y1) {
    QPoint a(qRound(x0), qRound(y0)), b(qRound(x1), qRound(y1));
    QTest::mouseMove(win, a);
    QTest::mousePress(win, Qt::LeftButton, Qt::NoModifier, a);
    for (int i = 1; i <= 8; ++i) QTest::mouseMove(win, a + (b - a) * i / 8);
    QTest::mouseRelease(win, Qt::LeftButton, Qt::NoModifier, b);
    QTest::qWait(400);  // past the double-click interval, so the next press is a new one
  }
  Q_INVOKABLE void callModuleAsync(QString mod, QString method, QVariantList args, QJSValue cb, int) {
    QStringList a{QString::fromLocal8Bit(qgetenv("SESS").isEmpty() ? "x" : qgetenv("SESS")), "call", mod, method};
    // Typed as the view sent them: bools and numbers bare, the rest as strings.
    for (auto& v : args) {
      const int t = v.typeId();
      if (t == QMetaType::Bool || t == QMetaType::Int || t == QMetaType::Double || t == QMetaType::LongLong) a << v.toString();
      else a << "str:" + v.toString();
    }
    auto* p = new QProcess(this);
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [p, cb](int, QProcess::ExitStatus) mutable {
      QByteArray out = p->readAllStandardOutput();
      QJsonObject o = QJsonDocument::fromJson(out.trimmed().split('\n').last()).object();
      QString res = o.value("result").toString();
      if (cb.isCallable()) cb.call({QJSValue(res)});
      p->deleteLater();
    });
    p->start(ctl, a);
  }
};

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  Bridge b; b.ctl = QString::fromLocal8Bit(qgetenv("CTL"));
  QQuickView v;
  v.rootContext()->setContextProperty("logos", &b);
  SandboxImagesMock sbi;
  if (qgetenv("SANDBOX_IMAGES") == "1") v.rootContext()->setContextProperty("SandboxImages", &sbi);
  b.win = &v;
  v.setResizeMode(QQuickView::SizeRootObjectToView);
  v.resize(1000, 1250);
  // WIN_GEOM="x,y,w,h": place the window (for recordings on a real X display).
  if (!qgetenv("WIN_GEOM").isEmpty()) {
    const QStringList g = QString::fromLocal8Bit(qgetenv("WIN_GEOM")).split(',');
    if (g.size() == 4) { v.setPosition(g[0].toInt(), g[1].toInt()); v.resize(g[2].toInt(), g[3].toInt()); }
  }
  if (!qgetenv("WIN_TITLE").isEmpty()) v.setTitle(QString::fromLocal8Bit(qgetenv("WIN_TITLE")));
  QObject::connect(v.engine(), &QQmlEngine::warnings, [](const QList<QQmlError>& w) { for (auto& e : w) fprintf(stderr, "QMLWARN %s\n", qPrintable(e.toString())); });
  v.setSource(QUrl::fromLocalFile(argv[1]));
  if (v.status() != QQuickView::Ready) { for (auto& e : v.errors()) fprintf(stderr, "ERR %s\n", qPrintable(e.toString())); return 1; }
  v.show();
  QString out = argv[2];
  QStringList steps = QString(argv[3]).split(";;");
  int i = 0;
  auto* t = new QTimer(&app);
  QObject::connect(t, &QTimer::timeout, [&]() {
    QImage img = v.grabWindow();
    img.save(QString("%1/%2.png").arg(out).arg(i, 2, 10, QChar('0')));
    if (i >= steps.size()) {
      // STAY=1: keep running after the steps (recordings); CMD_FILE: evaluate lines appended to it.
      if (qgetenv("STAY") == "1") { t->stop(); return; }
      app.quit(); return;
    }
    QQmlExpression ex(QQmlEngine::contextForObject(v.rootObject()), v.rootObject(), steps[i]);
    ex.evaluate();
    if (ex.hasError()) fprintf(stderr, "STEPERR %s: %s\n", qPrintable(steps[i]), qPrintable(ex.error().toString()));
    i++;
  });
  t->start(2500);
  const QString cmdFile = QString::fromLocal8Bit(qgetenv("CMD_FILE"));
  qint64 cmdPos = 0;
  if (!cmdFile.isEmpty()) {
    auto* c = new QTimer(&app);
    QObject::connect(c, &QTimer::timeout, [&, cmdFile]() {
      QFile f(cmdFile);
      if (!f.open(QIODevice::ReadOnly)) return;
      if (f.size() < cmdPos) cmdPos = 0;
      f.seek(cmdPos);
      const QByteArray chunk = f.readAll();
      const int end = chunk.lastIndexOf('\n');
      if (end < 0) return;
      cmdPos += end + 1;
      for (const QByteArray& raw : chunk.left(end).split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty()) continue;
        QQmlExpression ex(QQmlEngine::contextForObject(v.rootObject()), v.rootObject(), line);
        const QVariant r = ex.evaluate();
        fprintf(stderr, "CMD %s => %s%s\n", qPrintable(line), qPrintable(r.toString()), ex.hasError() ? qPrintable(" ERR " + ex.error().toString()) : "");
      }
    });
    c->start(300);
  }
  return app.exec();
}
#include "harness.moc"
