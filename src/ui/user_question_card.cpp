#include "user_question_card.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::ai::ui {
namespace {
namespace ports = loom_ai::ports;

QLabel* plainLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

bool sameView(const UserQuestionView& a, const UserQuestionView& b)
{
    return a.digest == b.digest && a.canAnswer == b.canAnswer && a.canCancel == b.canCancel && a.status == b.status &&
        a.submission.has_value() == b.submission.has_value() && (!a.submission ||
        ports::userQuestionSubmissionDigest(a.batch, *a.submission) == ports::userQuestionSubmissionDigest(b.batch, *b.submission));
}
} // namespace

UserQuestionCard::UserQuestionCard(QWidget* parent) : QFrame(parent)
{
    setObjectName(QStringLiteral("loomAiUserQuestion"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 8);
    layout->setSpacing(6);
    auto* header = new QHBoxLayout;
    auto* title = plainLabel(tr("用户询问"), this);
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    header->addWidget(title, 1);
    batches_ = new QComboBox(this);
    batches_->setObjectName(QStringLiteral("loomAiQuestionBatches"));
    batches_->setAccessibleName(tr("问题批次"));
    header->addWidget(batches_);
    layout->addLayout(header);
    body_ = new QVBoxLayout;
    body_->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(body_);
    connect(batches_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { showPage(); });
    hide();
}

void UserQuestionCard::setQuestions(std::optional<UserQuestionView> current, QVector<UserQuestionView> earlier)
{
    if (current_.has_value() == current.has_value() && (!current || sameView(*current_, *current)) &&
        std::equal(earlier.begin(), earlier.end(), earlier_.begin(), earlier_.end(), sameView)) return;
    const auto oldDigest = current_ ? current_->digest : QByteArray{};
    const auto selection = batches_->currentData().toByteArray();
    current_ = std::move(current);
    earlier_ = std::move(earlier);
    const QSignalBlocker blocker(batches_);
    batches_->clear();
    if (current_) batches_->addItem(tr("当前问题"), current_->digest);
    for (int i = 0; i < earlier_.size(); ++i) {
        const auto& view = earlier_.at(i);
        batches_->addItem(tr("历史问题 %1").arg(i + 1), view.digest);
    }
    const auto currentDigest = current_ ? current_->digest : QByteArray{};
    const auto restored = currentDigest == oldDigest ? batches_->findData(selection) : -1;
    batches_->setCurrentIndex(restored >= 0 ? restored : (current_ ? 0 : batches_->count() - 1));
    batches_->setVisible(batches_->count() > 1);
    showPage();
    setVisible(current_.has_value() || !earlier_.isEmpty());
}

bool UserQuestionCard::ownsComposer() const
{
    return current_ && (current_->canAnswer || current_->canCancel);
}

void UserQuestionCard::clearDrafts()
{
    drafts_.clear();
}

const UserQuestionView* UserQuestionCard::selectedView() const
{
    const auto index = batches_->currentIndex();
    if (index < 0) return nullptr;
    if (index == 0 && current_) return &*current_;
    return &earlier_.at(index - int(current_.has_value()));
}

void UserQuestionCard::showPage()
{
    if (auto* old = form_) {
        form_ = nullptr;
        old->hide();
        body_->removeWidget(old);
        for (auto* widget : old->findChildren<QWidget*>()) widget->setObjectName({});
        old->deleteLater();
    }
    feedback_ = nullptr;
    const auto* view = selectedView();
    if (!view) return;
    const auto key = view->digest;
    auto& draft = drafts_[key];
    const bool editable = view->canAnswer && !view->submission;
    if (view->submission) draft.answers.clear();
    if (editable && draft.answers.isEmpty()) {
        for (const auto& question : view->batch.questions) {
            ports::UserQuestionAnswer answer{question.id, {}, {}, false};
            const auto recommendation = std::find_if(question.options.cbegin(), question.options.cend(),
                [](const auto& choice) { return choice.recommended; });
            if (recommendation != question.options.cend()) answer.optionIds.append(recommendation->id);
            draft.answers.append(answer);
        }
    }
    const auto page = draft.page;
    const auto& question = view->batch.questions.at(page);
    const auto answer = view->submission ? view->submission->answers.at(page) :
        (editable ? draft.answers.at(page) : ports::UserQuestionAnswer{});

    auto* form = form_ = new QWidget(this);
    const auto isCurrent = [this, form] { return form_ == form; };
    auto* layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    if (!view->status.isEmpty()) layout->addWidget(plainLabel(view->status, form));

    auto* scroll = new QScrollArea(form);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setMinimumHeight(95);
    scroll->setMaximumHeight(184);
    auto* content = new QWidget(scroll);
    auto* fields = new QVBoxLayout(content);
    fields->setContentsMargins(0, 0, 8, 0);
    fields->setSpacing(5);
    if (!question.header.isEmpty()) fields->addWidget(plainLabel(question.header, content));
    auto* prompt = plainLabel(question.prompt, content);
    prompt->setObjectName(QStringLiteral("loomAiQuestionPrompt"));
    prompt->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fields->addWidget(prompt);

    QVector<QAbstractButton*> buttons;
    for (const auto& option : question.options) {
        const auto label = option.recommended && !option.label.endsWith(QStringLiteral("(Recommended)")) ?
            tr("%1（推荐）").arg(option.label) : option.label;
        QAbstractButton* button = question.multiSelect ? static_cast<QAbstractButton*>(new QCheckBox(label, content)) :
            new QRadioButton(label, content);
        button->setAutoExclusive(false);
        button->setObjectName(QStringLiteral("loomAiQuestionOption"));
        button->setProperty("optionId", option.id);
        button->setChecked(answer.optionIds.contains(option.id));
        button->setEnabled(editable);
        fields->addWidget(button);
        if (!option.description.isEmpty()) fields->addWidget(plainLabel(option.description, content));
        buttons.append(button);
    }
    auto* custom = new QPlainTextEdit(answer.customText, content);
    custom->setObjectName(QStringLiteral("loomAiQuestionCustomText"));
    custom->setAccessibleName(tr("自定义答复"));
    custom->setPlaceholderText(tr("输入自定义答复"));
    custom->setMaximumHeight(64);
    custom->setReadOnly(!editable);
    custom->setVisible(editable || !answer.customText.isEmpty());
    fields->addWidget(custom);
    auto* skipped = plainLabel(tr("已跳过本题"), content);
    skipped->setVisible(answer.skipped);
    fields->addWidget(skipped);
    fields->addStretch(1);
    scroll->setWidget(content);
    layout->addWidget(scroll);

    feedback_ = plainLabel({}, form);
    feedback_->hide();
    layout->addWidget(feedback_);
    auto* actions = new QHBoxLayout;
    layout->addLayout(actions);
    auto* previous = new QPushButton(tr("上一题"), form);
    previous->setObjectName(QStringLiteral("loomAiQuestionPrevious"));
    previous->setEnabled(page > 0);
    actions->addWidget(previous);
    actions->addWidget(plainLabel(tr("%1 / %2").arg(page + 1).arg(view->batch.questions.size()), form));
    auto* next = new QPushButton(tr("下一题"), form);
    next->setObjectName(QStringLiteral("loomAiQuestionNext"));
    next->setEnabled(page + 1 < view->batch.questions.size());
    actions->addWidget(next);
    actions->addStretch(1);
    connect(previous, &QPushButton::clicked, form, [this, isCurrent] { if (isCurrent()) movePage(-1); });
    connect(next, &QPushButton::clicked, form, [this, isCurrent] { if (isCurrent()) movePage(1); });

    auto* skip = new QPushButton(answer.skipped ? tr("恢复作答") : tr("跳过本题"), form);
    skip->setObjectName(QStringLiteral("loomAiQuestionSkip"));
    skip->setVisible(editable);
    actions->addWidget(skip);
    if (editable) {
        auto syncFields = [this, buttons, custom, skip, skipped](const ports::UserQuestionAnswer& item) {
            const QSignalBlocker customSignals(custom);
            if (custom->toPlainText().trimmed() != item.customText) custom->setPlainText(item.customText);
            for (auto* option : buttons) {
                const QSignalBlocker buttonSignals(option);
                option->setChecked(item.optionIds.contains(option->property("optionId").toString()));
            }
            skip->setText(item.skipped ? tr("恢复作答") : tr("跳过本题"));
            skipped->setVisible(item.skipped);
        };
        for (auto* button : buttons) {
            connect(button, &QAbstractButton::clicked, form,
                [this, isCurrent, buttons, key, page, button, multi = question.multiSelect, syncFields](bool checked) {
                if (!isCurrent()) return;
                auto& item = drafts_[key].answers[page];
                item.skipped = false;
                item.optionIds.clear();
                if (multi) {
                    for (auto* option : buttons)
                        if (option->isChecked()) item.optionIds.append(option->property("optionId").toString());
                } else if (checked) {
                    item.optionIds.append(button->property("optionId").toString());
                    item.customText.clear();
                }
                feedback_->hide();
                syncFields(item);
                if (!multi && checked) movePage(1);
            });
        }
        connect(custom, &QPlainTextEdit::textChanged, form, [this, isCurrent, custom, key, page, multi = question.multiSelect, syncFields] {
            if (!isCurrent()) return;
            auto& item = drafts_[key].answers[page];
            item.customText = custom->toPlainText().trimmed();
            item.skipped = false;
            if (!multi && !item.customText.isEmpty()) item.optionIds.clear();
            feedback_->hide();
            syncFields(item);
        });
        connect(skip, &QPushButton::clicked, form, [this, isCurrent, key, page, syncFields] {
            if (!isCurrent()) return;
            auto& item = drafts_[key].answers[page];
            item.optionIds.clear();
            item.customText.clear();
            item.skipped = !item.skipped;
            feedback_->hide();
            syncFields(item);
            if (item.skipped) movePage(1);
        });
    }

    if (view->canCancel) {
        auto* cancel = new QPushButton(tr("取消询问"), form);
        cancel->setObjectName(QStringLiteral("loomAiCancelQuestion"));
        actions->addWidget(cancel);
        connect(cancel, &QPushButton::clicked, form, [this, isCurrent] {
            const auto* current = selectedView();
            if (!isCurrent() || !current || !current->canCancel) return;
            const auto run = current->batch.scope.runId;
            const auto digest = current->digest;
            Q_EMIT cancelled(run, digest);
        });
    }
    if (view->canAnswer) {
        auto* send = new QPushButton(view->submission ? tr("继续已提交答复") : tr("提交答复"), form);
        send->setObjectName(QStringLiteral("loomAiSubmitQuestion"));
        actions->addWidget(send);
        const auto submit = [this, isCurrent] { if (isCurrent()) submitAnswers(); };
        connect(send, &QPushButton::clicked, form, submit);
        auto* shortcut = new QShortcut(QKeySequence(Qt::CTRL + Qt::Key_Return), form);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, form, submit);
    }
    body_->addWidget(form);
    form->show();
}

void UserQuestionCard::movePage(int delta)
{
    const auto* view = selectedView();
    if (!view) return;
    auto& page = drafts_[view->digest].page;
    const auto target = page + delta;
    if (target < 0 || target >= view->batch.questions.size()) return;
    page = target;
    showPage();
}

void UserQuestionCard::submitAnswers()
{
    const auto* view = selectedView();
    if (!view || !view->canAnswer) return;
    auto& draft = drafts_[view->digest];
    const auto submission = view->submission.value_or(ports::UserQuestionSubmission{view->digest, draft.answers});
    if (ports::userQuestionSubmissionDigest(view->batch, submission).isEmpty()) {
        for (int i = 0; i < draft.answers.size(); ++i) {
            const auto& answer = draft.answers.at(i);
            if ((!answer.skipped && answer.optionIds.isEmpty() && answer.customText.isEmpty()) ||
                !ports::user_question_detail::validText(answer.customText, 4096, true)) {
                draft.page = i;
                showPage();
                break;
            }
        }
        feedback_->setText(tr("请逐题作答或跳过。自定义答复最多 4096 个字符。"));
        feedback_->show();
        return;
    }
    const auto run = view->batch.scope.runId;
    Q_EMIT submitted(run, submission);
}

} // namespace loom::ai::ui
