#include "workspace_media_pane.hpp"
#include <QBuffer>
#include <QCheckBox>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QUuid>
#include <QVBoxLayout>
#include <QtEndian>
#include <algorithm>

namespace loom::ai::ui {
using namespace loom_ai::ports;
namespace {
bool validDigest(const QByteArray& hash)
{
    return hash.size() == 64 && std::all_of(hash.cbegin(), hash.cend(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

QImage decodePage(const QByteArray& bytes)
{
    static const QByteArray signature = QByteArray::fromHex("89504e470d0a1a0a");
    if (bytes.size() < 45 || bytes.size() > maxWorkspaceMediaPngBytes || !bytes.startsWith(signature)) return {};
    const auto* data = reinterpret_cast<const uchar*>(bytes.constData());
    constexpr int first = 8;
    if (qFromBigEndian<quint32>(data + first) != 13 || bytes.mid(first + 4,4) != "IHDR") return {};
    const auto width = qFromBigEndian<quint32>(data + first + 8), height = qFromBigEndian<quint32>(data + first + 12);
    if (!width || !height || width > maxWorkspaceMediaDimension || height > maxWorkspaceMediaDimension) return {};
    bool ended = false;
    for (int offset = first; offset < bytes.size();) {
        if (bytes.size() - offset < 12) return {};
        const auto length = qFromBigEndian<quint32>(data + offset);
        if (length > quint32(bytes.size() - offset - 12)) return {};
        const auto type = bytes.mid(offset + 4, 4);
        if (type == "IHDR" && offset != first) return {};
        offset += int(length) + 12;
        if (type == "IEND") {
            if (length != 0 || offset != bytes.size() || qFromBigEndian<quint32>(data + offset - 4) != 0xae426082) return {};
            ended = true;
        }
    }
    if (!ended) return {};
    QBuffer input;
    input.setData(bytes);
    if (!input.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&input, "png");
    reader.setAutoDetectImageFormat(false);
    const QSize expected{int(width), int(height)};
    if (reader.size() != expected) return {};
    auto frame = reader.read();
    return frame.size() == expected ? frame : QImage{};
}
}

QString workspaceMediaType(const QString& path)
{
    static const QHash<QString,QString> types{{"pdf","application/pdf"},{"png","image/png"},{"jpg","image/jpeg"},
        {"jpeg","image/jpeg"},{"jpe","image/jpeg"},{"bmp","image/bmp"},{"gif","image/gif"},{"webp","image/webp"}};
    return types.value(QFileInfo(path).suffix().toLower());
}

WorkspaceMediaPane::WorkspaceMediaPane(QWidget* parent) : QWidget(parent)
{
    setObjectName("loomAiMediaPane");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    scroll_ = new QScrollArea(this);
    scroll_->setAlignment(Qt::AlignCenter);
    image_ = new QLabel(scroll_);
    image_->setObjectName("loomAiMediaImage");
    image_->setAccessibleName(tr("只读页面预览"));
    scroll_->setWidget(image_);
    layout->addWidget(scroll_, 1);
    auto* actions = new QHBoxLayout;
    previous_ = new QPushButton(tr("上一页"), this);
    previous_->setObjectName("loomAiMediaPrevious");
    next_ = new QPushButton(tr("下一页"), this);
    next_->setObjectName("loomAiMediaNext");
    number_ = new QLabel(this);
    number_->setObjectName("loomAiMediaPage");
    refresh_ = new QPushButton(tr("重新读取首页"), this);
    refresh_->setObjectName("loomAiMediaRefresh");
    fit_ = new QCheckBox(tr("适应窗口"), this);
    fit_->setObjectName("loomAiMediaFit");
    fit_->setChecked(true);
    actions->addWidget(previous_);
    actions->addWidget(number_);
    actions->addWidget(next_);
    layout->addLayout(actions);
    auto* sizing = new QHBoxLayout;
    sizing->addWidget(fit_);
    sizing->addWidget(refresh_);
    layout->addLayout(sizing);
    connect(previous_, &QPushButton::clicked, this, [this] { requestPage(page_ - 1, false); });
    connect(next_, &QPushButton::clicked, this, [this] { requestPage(page_ + 1, false); });
    connect(refresh_, &QPushButton::clicked, this, [this] { requestPage(0, true); });
    connect(fit_, &QCheckBox::toggled, this, [this] { scale(); });
    scroll_->viewport()->installEventFilter(this);
    controls();
}

void WorkspaceMediaPane::reset()
{
    emit invalidated();
    request_.clear(); path_.clear(); type_.clear(); digest_.clear();
    available_ = false; page_ = -1; pages_ = 0;
    pixmap_ = {};
    image_->clear();
    image_->resize(0, 0);
    controls();
}
void WorkspaceMediaPane::open(const QString& path, const QString& type, bool available)
{
    reset();
    path_ = path; type_ = type; available_ = available;
    if (available_) requestPage(0,true);
    else { controls(); emit feedback(tr("此文件需要启用支持图片和 PDF 预览的 Files 插件。")); }
}
void WorkspaceMediaPane::requestPage(int page, bool refresh)
{
    if (!available_ || path_.isEmpty() || !request_.isEmpty() || (!refresh && (digest_.isEmpty() || page < 0 || page >= pages_))) return;
    if (refresh) { digest_.clear(); page_ = -1; pages_ = 0; pixmap_ = {}; image_->clear(); image_->resize(0,0); }
    requestedPage_ = page;
    request_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    controls();
    emit feedback(tr("正在读取 %1…").arg(path_));
    emit requested(request_, path_, page, digest_);
}
void WorkspaceMediaPane::deliver(const QString& request, const WorkspaceMediaPreview& result, const QString& error)
{
    if (request.isEmpty() || request != request_) return;
    request_.clear();
    const bool pdf = type_ == "application/pdf";
    const bool response = error.isEmpty() && result.mediaType == type_ && result.page == requestedPage_ &&
        result.page >= 0 && result.page < result.pageCount && result.pageCount <= 1000 && (pdf || result.pageCount == 1) &&
        validDigest(result.sha256) && (digest_.isEmpty() || (digest_ == result.sha256 && pages_ == result.pageCount));
    const auto frame = response ? decodePage(result.png) : QImage{};
    if (frame.isNull()) {
        digest_.clear(); page_ = -1; pages_ = 0;
        pixmap_ = {}; image_->clear(); image_->resize(0,0);
        controls();
        emit feedback(error.isEmpty() ? tr("预览内容、版本或页码无法核验，请重新读取首页。") :
                      tr("%1。请重新读取首页。").arg(error));
        return;
    }
    page_ = result.page; pages_ = result.pageCount; digest_ = result.sha256;
    pixmap_ = QPixmap::fromImage(frame);
    controls(); scale();
    emit feedback(tr("%1 · %2 × %3").arg(path_).arg(frame.width()).arg(frame.height()));
}
void WorkspaceMediaPane::controls()
{
    const bool pdf = type_ == "application/pdf";
    const bool ready = available_ && request_.isEmpty();
    previous_->setVisible(pdf); next_->setVisible(pdf); number_->setVisible(pdf);
    previous_->setEnabled(ready && page_ > 0);
    next_->setEnabled(ready && page_ >= 0 && page_ < pages_ - 1);
    number_->setText(page_ >= 0 ? tr("第 %1 / %2 页").arg(page_ + 1).arg(pages_) : QString{});
    refresh_->setEnabled(ready && !path_.isEmpty());
    fit_->setEnabled(!pixmap_.isNull());
}
void WorkspaceMediaPane::scale()
{
    const bool fit = fit_->isChecked();
    scroll_->setHorizontalScrollBarPolicy(fit ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
    scroll_->setVerticalScrollBarPolicy(fit ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
    if (pixmap_.isNull()) return;
    const auto bounds = scroll_->viewport()->size().boundedTo(pixmap_.size());
    if (fit && bounds.isEmpty()) return;
    const auto value = fit ? pixmap_.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation) : pixmap_;
    image_->setPixmap(value);
    image_->resize(value.size());
}
bool WorkspaceMediaPane::eventFilter(QObject* object, QEvent* event)
{
    if (object == scroll_->viewport() && event->type() == QEvent::Resize) scale();
    return QWidget::eventFilter(object,event);
}
}
