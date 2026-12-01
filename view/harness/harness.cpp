// Renders view/Main.qml offscreen with a mock `logos` whose morpheus_client.status() comes from a fixture
// file (changed between shots), saves screenshots and fails on QML warnings. usage: harness Main.qml fixtures-dir out
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJSValue>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickView>
#include <QQuickItem>
#include <QTimer>
#include <QEventLoop>
#include <cstdio>

static int g_warnings = 0;
static void handler(QtMsgType t, const QMessageLogContext&, const QString& m) {
    if (t >= QtWarningMsg) { g_warnings++; fprintf(stderr, "QML %s\n", m.toUtf8().constData()); }
}
class MockLogos : public QObject {
    Q_OBJECT
public:
    QString status;
    Q_INVOKABLE QString callModule(const QString&, const QString& method, const QVariantList&) {
        return method == "status" ? status : QStringLiteral("{\"ok\":true}");
    }
    Q_INVOKABLE void callModuleAsync(const QString& mod, const QString& method, const QVariantList& args, const QJSValue& cb, int) {
        const QString r = callModule(mod, method, args);
        QJSValue f = cb;
        QTimer::singleShot(0, this, [f, r]() mutable { f.call({QJSValue(r)}); });
    }
};
static void spin(int ms) { QEventLoop l; QTimer::singleShot(ms, &l, &QEventLoop::quit); l.exec(); }

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    if (argc < 4) { fprintf(stderr, "usage: harness Main.qml fixtures-dir out\n"); return 2; }
    qInstallMessageHandler(handler);
    MockLogos logos;
    QQuickView view;
    view.engine()->rootContext()->setContextProperty("logos", &logos);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.resize(1000, 900);
    const QString out = argv[3];
    QDir().mkpath(out);
    const QStringList shots = {"starting", "funding", "ready"};
    bool loaded = false;
    for (const QString& s : shots) {
        QFile f(QString(argv[2]) + "/" + s + ".json");
        if (!f.open(QIODevice::ReadOnly)) { fprintf(stderr, "missing fixture %s\n", s.toUtf8().constData()); return 2; }
        logos.status = QString::fromUtf8(f.readAll());
        if (!loaded) { view.setSource(QUrl::fromLocalFile(argv[1])); view.show(); loaded = true; }
        else QMetaObject::invokeMethod(view.rootObject(), "refresh");
        spin(600);
        view.grabWindow().save(out + "/" + s + ".png");
    }
    fprintf(stderr, "QML warnings: %d\n", g_warnings);
    return g_warnings ? 1 : 0;
}
#include "harness.moc"
