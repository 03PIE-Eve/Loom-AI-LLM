#include "installed_images.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QImage>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>

namespace {
const QString sourceName = QStringLiteral("private-swatch-source.png");
const QString firstPrompt = QStringLiteral("What color is the left half of the image? Reply with one English color word.");
const QString followupPrompt = QStringLiteral("Repeat the color you just answered, using the same one word.");
const QString imageAnswer = QStringLiteral("The fixture saw red and blue pixels.");
const QString textAnswer = QStringLiteral("The text-only follow-up arrived.");

void chooseImage(const InstalledHost& host, const QString& path)
{
    auto* add = control<QPushButton>(host, "loomAiAddImage");
    verify(add->isVisible() && add->isEnabled(), "an enabled image model should expose the image picker");
    add->click();
    auto* picker = control<QFileDialog>(host, "loomAiImagePicker");
    verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
        "could not select the synthetic image in the installed picker");
    picker->reject();
}

void replace(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    verify(file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit(),
        "could not replace the synthetic image at its original path");
}

void expectImageHistory(const InstalledHost& host, bool includesFollowup)
{
    const bool live = !qEnvironmentVariableIsEmpty("LOOM_AI_TEST_IMAGE_ENDPOINT");
    until([&] {
        const auto labels = host.chat()->findChildren<QLabel*>("loomAiHistoryImage");
        const bool answersComplete = live ? answersWith(host, QStringLiteral("red"), Qt::CaseInsensitive) == (includesFollowup ? 2 : 1)
                                         : answersWith(host, imageAnswer) == 1 && (!includesFollowup || answersWith(host, textAnswer) == 1);
        return labels.size() == 1 && labels.first()->text().contains(sourceName) && answersComplete &&
               control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "installed history did not restore the image label and its answers", live ? 80000 : 15000);
}

void expectLocalPreview(const InstalledHost& host, const QString& screenshot)
{
    auto* open = control<QPushButton>(host, "loomAiOpenHistoryImage");
    until([&] { return open->isVisible() && open->isEnabled(); },
        "the admitted image should have a preview action");
    open->click();
    auto* dialog = control<QDialog>(host, "loomAiHistoryImagePreview");
    auto* pixels = dialog->findChild<QLabel*>("loomAiHistoryImagePixels");
    verify(pixels != nullptr, "the preview did not create the image view");
    until([&] { return dialog->isVisible() && !pixels->pixmap(Qt::ReturnByValue).isNull(); },
        "the preview did not decode stored pixels");
    const auto frame = pixels->pixmap(Qt::ReturnByValue).toImage();
    verify(frame.pixelColor(frame.width() / 4, frame.height() / 2) == QColor(224, 33, 42)
            && frame.pixelColor(frame.width() * 3 / 4, frame.height() / 2) == QColor(26, 78, 223),
        "the preview did not use the original admitted pixels");
    verify(dialog->grab().save(screenshot), "could not capture the local image preview");
    dialog->reject();
}
}

void exerciseInstalledImages(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen)
{
    const QDir root(trial);
    const QDir captures(evidence);
    const auto sourcePath = root.filePath(sourceName);
    auto* addImage = control<QPushButton>(host, "loomAiAddImage");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL");
    until([&] { return !model.isEmpty() && control<QPushButton>(host, "loomAiModel")->text().contains(model); },
        "installed image trial did not open its isolated model configuration");
    if (reopen) {
        verify(!QFile::exists(sourcePath) && addImage->isVisible(), "cold start did not retain the model's image setting");
        expectImageHistory(host, true);
        expectLocalPreview(host, captures.filePath(QStringLiteral("image-preview-reopened.png")));
        host.capture(captures.filePath(QStringLiteral("image-reopened.png")));
        return;
    }

    verify(!addImage->isVisible(), "the configured model should not inherit image input from a different route");
    control<QPushButton>(host, "loomAiModel")->click();
    auto* settings = control<QDialog>(host, "loomAiModelSettings");
    auto* capability = settings->findChild<QCheckBox*>("loomAiEnableImageInput");
    auto* actions = settings->findChild<QDialogButtonBox*>("loomAiModelActions");
    verify(capability && capability->isEnabled() && !capability->isChecked() && actions,
        "the loopback model should be explicitly opted into image input");
    capability->click();
    actions->button(QDialogButtonBox::Save)->click();
    until([&] { return addImage->isVisible() && addImage->isEnabled(); }, "configured image input did not appear");

    QFile original(sourcePath);
    QFile replacement(root.filePath(QStringLiteral("replacement.png")));
    verify(original.open(QIODevice::ReadOnly) && replacement.open(QIODevice::ReadOnly), "missing image wire fixtures");
    const auto originalBytes = original.readAll();
    const auto replacementBytes = replacement.readAll();
    original.close();
    replacement.close();
    verify(!originalBytes.isEmpty() && !replacementBytes.isEmpty() && originalBytes != replacementBytes,
        "image replacement fixture must have different pixels");
    chooseImage(host, sourcePath);
    auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
    auto* send = control<QPushButton>(host, "loomAiSend");
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    prompt->setPlainText(firstPrompt);
    verify(consent->isVisible() && !consent->isChecked() && !send->isEnabled(),
        "image attachment must remain unsent before the current turn is approved");
    replace(sourcePath, replacementBytes);
    consent->click();
    verify(send->isEnabled(), "approved image prompt should permit a send attempt");
    send->click();
    until([&] { return control<QLabel>(host, "loomAiStatus")->text().contains("The selected image changed"); },
        "changed image did not require replacement selection");

    replace(sourcePath, originalBytes);
    chooseImage(host, sourcePath);
    verify(!consent->isChecked() && !send->isEnabled(), "selecting a replacement kept the previous image approval");
    consent->click();
    verify(send->isEnabled(), "the reselected and approved source was not ready to send");
    send->click();
    expectImageHistory(host, false);
    host.capture(captures.filePath(QStringLiteral("image-answer.png")));
    verify(QFile::remove(sourcePath), "could not remove the approved source after its Run completed");
    expectLocalPreview(host, captures.filePath(QStringLiteral("image-preview.png")));

    submit(host, followupPrompt);
    auto* history = control<QDialog>(host, "loomAiHistoryConsent");
    auto* include = history->findChild<QPushButton*>("loomAiIncludeHistory");
    verify(history->isVisible() && include, "an image turn should require review of the next turn's text history");
    include->click();
    expectImageHistory(host, true);
}
