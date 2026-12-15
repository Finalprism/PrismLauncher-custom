/// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PrismLaucher - Minecraft Launcher
 *  Copyright (C) 2023 Rachel Powers <508861+Ryex@users.noreply.github.com>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2013-2021 MultiMC Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");
 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */

#include "ProgressDialog.h"
#include <QPoint>
#include "ui_ProgressDialog.h"

#include <QDebug>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QTime>
#include <QtAlgorithms>
#include <limits>

#include "tasks/Task.h"
#include "ui/widgets/SubTaskProgressBar.h"

// map a value in a numeric range of an arbitrary type to between 0 and INT_MAX
// for getting the best precision out of the qt progress bar
template <typename T>
std::tuple<int, int> map_int_zero_max(T current, T range_max, T range_min)
    requires(std::is_arithmetic_v<T>)
{
    int int_max = std::numeric_limits<int>::max();

    auto type_range = range_max - range_min;
    if (type_range == 0) {
        return { 0, int_max };
    }
    double percentage = static_cast<double>(current - range_min) / static_cast<double>(type_range);
    int mapped_current = percentage * int_max;

    return { mapped_current, int_max };
}

ProgressDialog::ProgressDialog(QWidget* parent) : QDialog(parent), ui(new Ui::ProgressDialog)
{
    ui->setupUi(this);
    this->setWindowFlags(this->windowFlags() & ~Qt::WindowContextHelpButtonHint);
    setAttribute(Qt::WidgetAttribute::WA_QuitOnClose, true);
    ui->overallProgressBar->setHidden(true);  // 检测到阶段进度时再显示
    changeProgress(0, 100);
    updateSize(true);
    hideSkipButton();
}

void ProgressDialog::hideSkipButton()
{
    ui->skipButton->setEnabled(false);
    ui->skipButton->setVisible(false);
    updateSize();
}

void ProgressDialog::showSkipButton(const QString& label)
{
    ui->skipButton->setAutoDefault(false);
    ui->skipButton->setDefault(false);
    ui->skipButton->setFocusPolicy(Qt::ClickFocus);
    ui->skipButton->setEnabled(true);
    ui->skipButton->setVisible(true);
    ui->skipButton->setText(label);
    updateSize();
}

void ProgressDialog::on_skipButton_clicked(bool checked)
{
    Q_UNUSED(checked);
    if (ui->skipButton->isEnabled())  // prevent other triggers from aborting
        m_task->abort();
}

ProgressDialog::~ProgressDialog()
{
    for (auto conn : this->m_taskConnections) {
        disconnect(conn);
    }
    qDeleteAll(taskProgress);
    taskProgress.clear();
    delete ui;
}

void ProgressDialog::updateSize(bool recenterParent)
{
    // 窗口尺寸固定，绝不让日志内容/状态文字的增减影响窗口大小。
    // 日志区用 QPlainTextEdit 的 AdjustIgnored + 内部滚动条吸收内容变化。
    QSize newSize = size();
    auto parent = this->parentWidget();
    if (recenterParent && parent) {
        auto newX = std::max(0, parent->x() + ((parent->width() - newSize.width()) / 2));
        auto newY = std::max(0, parent->y() + ((parent->height() - newSize.height()) / 2));
        this->move(newX, newY);
    }
}

int ProgressDialog::execWithTask(Task* task)
{
    this->m_task = task;

    if (!task) {
        qDebug() << "Programmer error: Progress dialog created with null task.";
        return QDialog::DialogCode::Accepted;
    }

    QDialog::DialogCode result{};
    if (handleImmediateResult(result)) {
        return result;
    }

    // Connect signals.
    this->m_taskConnections.push_back(connect(task, &Task::started, this, &ProgressDialog::onTaskStarted));
    this->m_taskConnections.push_back(connect(task, &Task::failed, this, &ProgressDialog::onTaskFailed));
    this->m_taskConnections.push_back(connect(task, &Task::succeeded, this, &ProgressDialog::onTaskSucceeded));
    this->m_taskConnections.push_back(connect(task, &Task::status, this, &ProgressDialog::changeStatus));
    this->m_taskConnections.push_back(connect(task, &Task::details, this, &ProgressDialog::changeStatus));
    this->m_taskConnections.push_back(connect(task, &Task::stepProgress, this, &ProgressDialog::changeStepProgress));
    this->m_taskConnections.push_back(connect(task, &Task::progress, this, &ProgressDialog::changeProgress));
    this->m_taskConnections.push_back(connect(task, &Task::aborted, this, &ProgressDialog::hide));
    this->m_taskConnections.push_back(connect(task, &Task::abortStatusChanged, ui->skipButton, &QPushButton::setEnabled));
    this->m_taskConnections.push_back(connect(task, &Task::abortButtonTextChanged, ui->skipButton, &QPushButton::setText));

    // 清空上一次任务的并行项进度条
    qDeleteAll(taskProgress);
    taskProgress.clear();
    m_loggedSteps.clear();
    ui->logTextEdit->clear();
    ui->overallProgressBar->setHidden(true);
    updateSize();

    // It's a good idea to start the task after we entered the dialog's event loop :^)
    if (!task->isRunning()) {
        QMetaObject::invokeMethod(task, &Task::start, Qt::QueuedConnection);
    } else {
        changeStatus(task->getStatus());
        changeProgress(task->getProgress(), task->getTotalProgress());
    }

    return QDialog::exec();
}

// TODO: only provide the unique_ptr overloads
int ProgressDialog::execWithTask(std::unique_ptr<Task>&& task)
{
    connect(this, &ProgressDialog::destroyed, task.get(), &Task::deleteLater);
    return execWithTask(task.release());
}
int ProgressDialog::execWithTask(std::unique_ptr<Task>& task)
{
    connect(this, &ProgressDialog::destroyed, task.get(), &Task::deleteLater);
    return execWithTask(task.release());
}

bool ProgressDialog::handleImmediateResult(QDialog::DialogCode& result)
{
    if (m_task->isFinished()) {
        if (m_task->wasSuccessful()) {
            result = QDialog::Accepted;
        } else {
            result = QDialog::Rejected;
        }
        return true;
    }
    return false;
}

Task* ProgressDialog::getTask()
{
    return m_task;
}

void ProgressDialog::onTaskStarted() {}

void ProgressDialog::onTaskFailed([[maybe_unused]] QString failure)
{
    reject();
    hide();
}

void ProgressDialog::onTaskSucceeded()
{
    accept();
    hide();
}

void ProgressDialog::changeStatus([[maybe_unused]] const QString& status)
{
    const QString text = m_task ? m_task->getStatus() : status;

    // 阶段进度文本本身不是 job 名，不覆盖状态栏；其余文本视为当前 job 名显示。
    if (!tryUpdateStageProgress(text) && !text.isEmpty()) {
        ui->globalStatusLabel->setText(text);
    }
}

bool ProgressDialog::tryUpdateStageProgress(const QString& status)
{
    // SequentialTask::updateState() -> "Executing task %1 out of %2"
    // 中文译文语序为 "执行 %2 中的任务 %1"，即总阶段数在前、当前阶段在后。
    static const QRegularExpression reEn(QStringLiteral("Executing\\s+task\\s+(\\d+)\\s+out\\s+of\\s+(\\d+)"));
    static const QRegularExpression reZh(QStringLiteral("执行\\s*(\\d+)\\s*中的任务\\s*(\\d+)"));

    auto m = reEn.match(status);
    int current = -1, total = -1;
    if (m.hasMatch()) {
        current = m.captured(1).toInt();
        total = m.captured(2).toInt();
    } else {
        m = reZh.match(status);
        if (m.hasMatch()) {
            total = m.captured(1).toInt();
            current = m.captured(2).toInt();
        }
    }

    if (current < 0 || total <= 0)
        return false;

    if (ui->overallProgressBar->isHidden())
        ui->overallProgressBar->setVisible(true);
    ui->overallProgressBar->setRange(0, total);
    ui->overallProgressBar->setValue(qBound(0, current, total));
    return true;
}

// 把 details（"进度\n速度(剩余时间)"）拆成当前项进度文字与速度文字
static void splitDetails(const QString& details, QString& outProgress, QString& outSpeed)
{
    const int newline = details.indexOf('\n');
    if (newline < 0) {
        outProgress = details;
        outSpeed.clear();
        return;
    }
    outProgress = details.left(newline);
    outSpeed = details.mid(newline + 1);
}

void ProgressDialog::appendLog(const QString& line)
{
    if (line.isEmpty())
        return;
    // 仅在用户本来就停在底部时自动跟随；用户上翻看历史时不打断
    auto* bar = ui->logTextEdit->verticalScrollBar();
    const bool wasAtBottom = bar->value() >= bar->maximum() - 8;

    const QString ts = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    ui->logTextEdit->appendPlainText(QStringLiteral("[%1] %2").arg(ts, line));

    if (wasAtBottom)
        bar->setValue(bar->maximum());
}

void ProgressDialog::updatePercent(qint64 current, qint64 total)
{
    QString text;
    if (total > 0) {
        const int percent = static_cast<int>((static_cast<double>(current) / static_cast<double>(total)) * 100.0);
        text = QStringLiteral("%1%").arg(qBound(0, percent, 100));
    }
    ui->globalPercentLabel->setText(text);
}

void ProgressDialog::addTaskProgress(const TaskStepProgress& progress)
{
    auto* bar = new SubTaskProgressBar(ui->downloadContainer);
    taskProgress.insert(progress.uid, bar);
    ui->downloadLayout->addWidget(bar);
}

void ProgressDialog::changeStepProgress(const TaskStepProgress& task_progress)
{
    // 每个并行下载项一个进度条：状态(文件名) + 速度(右侧) + 进度
    if (!taskProgress.contains(task_progress.uid))
        addTaskProgress(task_progress);
    auto* task_bar = taskProgress.value(task_progress.uid);

    QString progressText, speedText;
    splitDetails(task_progress.details, progressText, speedText);

    task_bar->setStatus(task_progress.status);
    // details 区域显示速度；若没有速度则退回到进度文字
    task_bar->setDetails(speedText.isEmpty() ? progressText : speedText);

    const auto [mapped_current, mapped_total] = map_int_zero_max<qint64>(task_progress.current, task_progress.total, 0);
    if (task_progress.total <= 0)
        task_bar->setRange(0, 0);  // 忙碌态
    else
        task_bar->setRange(0, mapped_total);
    task_bar->setValue(mapped_current);

    // 完成的项从并行区移除，只留下正在下载的项
    if (task_progress.isDone()) {
        taskProgress.remove(task_progress.uid);
        delete task_bar;
    }

    // 日志区：每个子任务的状态变化记一行，完成/失败单独记一行，避免刷屏
    const QString key = task_progress.uid.toString();
    if (!m_loggedSteps.contains(key)) {
        m_loggedSteps.insert(key);
        appendLog(task_progress.status.isEmpty() ? task_progress.details : task_progress.status);
    }
    if (task_progress.isDone()) {
        const QString doneKey = key + QStringLiteral(":done");
        if (!m_loggedSteps.contains(doneKey)) {
            m_loggedSteps.insert(doneKey);
            appendLog(task_progress.state == TaskStepState::Succeeded
                          ? QStringLiteral("[完成] ") + task_progress.status
                          : QStringLiteral("[失败] ") + task_progress.status);
        }
    }
}

void ProgressDialog::changeProgress(qint64 current, qint64 total)
{
    ui->globalProgressBar->setMaximum(total);
    ui->globalProgressBar->setValue(current);
    updatePercent(current, total);
}

void ProgressDialog::keyPressEvent(QKeyEvent* e)
{
    if (ui->skipButton->isVisible()) {
        if (e->key() == Qt::Key_Escape) {
            on_skipButton_clicked(true);
            return;
        } else if (e->key() == Qt::Key_Tab) {
            ui->skipButton->setFocusPolicy(Qt::StrongFocus);
            ui->skipButton->setFocus();
            ui->skipButton->setAutoDefault(true);
            ui->skipButton->setDefault(true);
            return;
        }
    }
    QDialog::keyPressEvent(e);
}

void ProgressDialog::closeEvent(QCloseEvent* e)
{
    if (m_task && m_task->isRunning()) {
        e->ignore();
    } else {
        QDialog::closeEvent(e);
    }
}
