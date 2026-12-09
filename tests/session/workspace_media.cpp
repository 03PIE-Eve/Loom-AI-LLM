#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTreeWidget>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
using View = loom::ai::ui::WorkbenchView;
namespace pr = plugin_runtime;
void check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
template<class F> void wait(F ready, const char* why)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 5000) { QApplication::processEvents(); QThread::msleep(1); }
    check(ready(),why);
}
template<class T> T* widget(QWidget* root, const char* name)
{
    auto* value = root->findChild<T*>(name); check(value, name); return value;
}
QByteArray png(QColor color)
{
    QImage image(800,400,QImage::Format_RGB32);
    image.fill(color);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    check(buffer.open(QIODevice::WriteOnly) && image.save(&buffer,"PNG"),"fixture image");
    return bytes;
}
class Files final : public WorkspaceFilesPort {
public:
    QByteArray source;
    QStringList reads;
    Task identify(QString path, pr::CancellationToken, std::shared_ptr<WorkspaceRoot> out) override
    { *out = {path,"new-root"}; return pr::completedTask(); }
    Task list(WorkspaceRoot,QString dir,pr::CancellationToken,std::shared_ptr<WorkspaceListing> out) override
    {
        check(dir.isEmpty(),"unexpected directory");
        out->entries = {{"note.md",false},{"sample.png",false},{"book.pdf",false}};
        return pr::completedTask();
    }
    Task readText(WorkspaceRoot,QString relative,QByteArray,pr::CancellationToken,std::shared_ptr<WorkspaceText> out) override
    {
        reads.append(relative);
        check(relative == "note.md", "binary routed to text reader");
        *out = {source, QCryptographicHash::hash(source,QCryptographicHash::Sha256).toHex()};
        return pr::completedTask();
    }
};
class Media final : public WorkspaceMediaPort {
public:
    struct Job { QString file; int page; QByteArray expected; pr::CancellationToken stop; std::shared_ptr<WorkspaceMediaPreview> out; pr::Promise<void> gate; };
    QVector<Job> jobs;
    Task render(WorkspaceRoot root, QString relative, int page, QByteArray digest, pr::CancellationToken stop, std::shared_ptr<WorkspaceMediaPreview> out) override
    {
        check(root.identity == "old-root" && root.path == "C:/media", "media root mismatch");
        jobs.append({relative,page,digest,stop,std::move(out),{}});
        return jobs.last().gate.task();
    }
    void complete(int i, QByteArray data, QByteArray digest, QString mime, int page, int count)
    {
        *jobs[i].out = {std::move(data),std::move(digest),std::move(mime),page,count};
        jobs[i].gate.resolve();
    }
};
void run()
{
    QTemporaryDir dir;
    QString id;
    {
        HistoryStore db(dir.path());
        id = db.createWorkspace("Media");
        db.changeWorkspaceRoot(db.workspaces().first(),"C:/media","old-root");
    }
    QSettings(dir.filePath("models.ini"),QSettings::IniFormat).setValue("catalog/workspace",id);
    const auto red = png(Qt::red), blue = png(Qt::blue);
    const QByteArray original(64,'a'), changed(64,'b');
    const auto privatePath = dir.filePath("unpublished.png");
    QFile privateFile(privatePath);
    check(privateFile.open(QIODevice::WriteOnly) && privateFile.write(red) == red.size(),"local private fixture");
    privateFile.close();
    auto files = std::make_shared<Files>();
    files->source = "# Heading\r\n\r\nFind ANSWER here. KEEP\xc2\xa0" "SPACE. ![external](" + QUrl::fromLocalFile(privatePath).toEncoded() + ")\r\n";
    auto media = std::make_shared<Media>();
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto registry = kernel.services();
    auto fs = registry.stage<WorkspaceFilesPort>({workspaceFilesKey},files).value();
    auto ms = registry.stage<WorkspaceMediaPort>({workspaceMediaKey},media).value();
    check(fs.publish().hasValue() && ms.publish().hasValue(),"publish");
    auto ref = registry.find<WorkspaceMediaPort>({workspaceMediaKey}).value();
    std::atomic_int calls = 0;
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& req,const Cancelled&,const TextDelta&) {
        ++calls;
        check(req.materials.size() == 1 && req.materials[0].content.toUtf8() == files->source,"formatted document entered model");
        return ModelResult{ModelStatus::Completed,{},"accepted",{}};
    },nullptr);
    SessionController session(dir.path(),model);
    session.bindTo({});
    session.files().attach(registry.find<WorkspaceFilesPort>({workspaceFilesKey}).value(),{});
    auto page = session.createPage();
    auto* view = static_cast<View*>(page.get());
    view->resize(1000,650); view->show();
    auto* browse = widget<QPushButton>(view,"loomAiBrowseFiles");
    wait([&]{return browse->isVisible();},"no browser");
    browse->click();
    auto* tree = widget<QTreeWidget>(view,"loomAiFileTree");
    auto* preview = widget<QPlainTextEdit>(view,"loomAiFilePreview");
    auto* format = widget<QCheckBox>(view,"loomAiMarkdownFormatted");
    auto* rich = widget<QTextBrowser>(view,"loomAiMarkdownPreview");
    auto* status = widget<QLabel>(view,"loomAiFileStatus");
    auto* attach = widget<QPushButton>(view,"loomAiAttachWorkspaceFile");
    auto* image = widget<QLabel>(view,"loomAiMediaImage");
    auto* number = widget<QLabel>(view,"loomAiMediaPage");
    auto* next = widget<QPushButton>(view,"loomAiMediaNext");
    auto* previous = widget<QPushButton>(view,"loomAiMediaPrevious");
    auto* refresh = widget<QPushButton>(view,"loomAiMediaRefresh");
    auto* fit = widget<QCheckBox>(view,"loomAiMediaFit");
    auto pix = [&] {return image->pixmap(Qt::ReturnByValue);};
    auto select = [&](int child){tree->setCurrentItem(tree->topLevelItem(0)->child(child));};
    wait([&]{return tree->topLevelItem(0) && tree->topLevelItem(0)->childCount()==3;},"tree");
    select(0);
    wait([&]{return format->isVisible() && attach->isEnabled();},"old Files lost text preview");
    format->click();
    check(rich->isVisible() && rich->toPlainText().startsWith("Heading") && !rich->openLinks() && !rich->openExternalLinks() &&
          rich->document()->toRawText().contains(QStringLiteral("KEEP\u00a0SPACE")) &&
          rich->document()->resource(QTextDocument::ImageResource,QUrl::fromLocalFile(privatePath)).value<QImage>().size() == QSize(1,1),
          "Markdown opened an external resource or literal source");
    select(1);
    check(!attach->isEnabled() && !refresh->isEnabled() && files->reads.size() == 1,"media gained authority from old Files");
    session.fileMedia().attach(ref,{});
    check(media->jobs.size() == 1 && media->jobs[0].expected.isEmpty(),"unexpected initial image request");
    media->complete(0,red,original,"image/png",0,1);
    wait([&]{return !pix().isNull();},"PNG image unavailable");
    check(!attach->isEnabled() && !next->isVisible() && fit->isChecked() && calls == 0,"image implicit material or send");
    fit->click();
    check(pix().size() == QSize(800,400),"original-size display");
    select(2);
    check(media->jobs.size() == 2 && media->jobs[1].file == "book.pdf","PDF selection not routed");
    media->complete(1,red,original,"application/pdf",0,2);
    wait([&]{return number->text().contains("1 / 2");},"first PDF page");
    next->click();
    check(media->jobs[2].expected == original && media->jobs[2].page == 1,"next page lost source digest");
    media->complete(2,blue,original,"application/pdf",1,2);
    wait([&]{return number->text().contains("2 / 2");},"second PDF page");
    check(previous->isEnabled() && !next->isEnabled() && pix().toImage().pixelColor(0,0) == QColor(Qt::blue),"wrong PDF page content");
    previous->click();
    media->complete(3,red,changed,"application/pdf",0,2);
    wait([&]{return pix().isNull() && refresh->isEnabled();},"changed digest displayed");
    refresh->click();
    check(media->jobs[4].page == 0 && media->jobs[4].expected.isEmpty(),"refresh retained obsolete version");
    media->complete(4,red.left(red.size()-12),changed,"application/pdf",0,2);
    wait([&]{return refresh->isEnabled() && pix().isNull();},"truncated PNG accepted");
    refresh->click();
    auto invalid = red;
    invalid.replace(16,4,QByteArray::fromHex("00010000"));
    media->complete(5,invalid,original,"application/pdf",0,2);
    wait([&]{return refresh->isEnabled() && pix().isNull();},"oversized dimensions decoded");
    refresh->click();
    media->complete(6,red,original,"image/jpeg",0,1);
    wait([&]{return refresh->isEnabled() && pix().isNull();},"wrong MIME accepted");
    refresh->click();
    const auto digest = QCryptographicHash::hash(files->source,QCryptographicHash::Sha256).toHex();
    view->fileBrowser()->searchPane()->matchOpened({"note.md",3,"ANSWER",digest},"ANSWER");
    check(media->jobs[7].stop.isCancellationRequested(),"search selection did not cancel page read");
    media->complete(7,red,original,"application/pdf",0,2);
    wait([&]{return preview->isVisible() && preview->textCursor().selectedText()=="ANSWER";},"late PDF replaced verified source match");
    format->click();
    attach->click();
    widget<QPlainTextEdit>(view,"loomAiPrompt")->setPlainText("Use the original markdown");
    widget<QCheckBox>(view,"loomAiAllowMaterialUpload")->click();
    auto* send = widget<QPushButton>(view,"loomAiSend");
    wait([&]{return send->isEnabled();},"material authorization");
    send->click();
    wait([&]{return calls==1 && view->findChild<QPushButton*>("loomAiReport");},"source attachment was not used");
    select(1);
    session.fileMedia().detach();
    check(media->jobs[8].stop.isCancellationRequested(),"retired service retained read");
    media->complete(8,blue,changed,"image/png",0,1);
    wait([&]{return !session.fileMedia().busy();},"retirement pending");
    check(pix().isNull() && !attach->isEnabled() && !refresh->isEnabled(),"retired media painted");
    select(0);
    wait([&]{return attach->isEnabled() && preview->isVisible();},"legacy text after retirement");
    session.fileMedia().attach(ref,{});
    select(1);
    view->fileBrowser()->rootRequested({});
    check(media->jobs[9].stop.isCancellationRequested(),"withdrawing root retained read");
    media->complete(9,red,original,"image/png",0,1);
    wait([&]{return !tree->topLevelItem(0) && !session.fileMedia().busy();},"cleared root did not settle");
    check(pix().isNull() && calls == 1 && !attach->isEnabled(),"old root restored cached pixels or upload");
    auto done = session.stop(); wait([&]{return done.isReady();},"stop");
    auto closed = kernel.close(); wait([&]{return closed.isReady();},"kernel");
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try {run(); return 0;}
    catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what()); return 1;}
}
