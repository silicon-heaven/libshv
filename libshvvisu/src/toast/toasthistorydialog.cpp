#include <shv/visu/toast/toasthistorydialog.h>

#include "ui_toasthistorydialog.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QMenu>
#include <QStringList>

#include <algorithm>

namespace shv::visu::toast {

ToastHistoryDialog::ToastHistoryDialog(QWidget *parent, const QList<ToastMessage> &messages) :
	QDialog(parent),
	ui(new Ui::ToastHistoryDialog)
{
	ui->setupUi(this);
	ui->twHistory->setSelectionBehavior(QAbstractItemView::SelectRows);
	ui->twHistory->setSelectionMode(QAbstractItemView::ExtendedSelection);

	auto *copy_action = new QAction(tr("Copy to clipboard"), ui->twHistory);
	copy_action->setShortcut(QKeySequence::Copy);
	copy_action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
	ui->twHistory->addAction(copy_action);

	connect(copy_action, &QAction::triggered, this, [this]() {
		auto selected_rows = ui->twHistory->selectionModel()->selectedRows();
		if (selected_rows.isEmpty()) {
			return;
		}

		std::sort(selected_rows.begin(), selected_rows.end(), [](const QModelIndex &left, const QModelIndex &right) {
			return left.row() < right.row();
		});

		QStringList rows;

		for (const auto &selected_row : selected_rows) {
			QStringList row_values;
			for (int column = 0; column < ui->twHistory->columnCount(); ++column) {
				auto *item = ui->twHistory->item(selected_row.row(), column);
				row_values.append(item ? item->text() : QString());
			}
			rows.append(row_values.join('\t'));
		}
		QApplication::clipboard()->setText(rows.join('\n'));
	});

	ui->twHistory->setContextMenuPolicy(Qt::CustomContextMenu);
	connect(ui->twHistory, &QTableWidget::customContextMenuRequested, this, [this, copy_action](const QPoint &pos) {
		auto *clicked_item = ui->twHistory->itemAt(pos);

		if (!clicked_item) {
			return;
		}

		const int row = clicked_item->row();
		if (!ui->twHistory->selectionModel()->isRowSelected(row, QModelIndex())) {
			return;
		}

		QMenu menu(this);
		menu.addAction(copy_action);
		menu.exec(ui->twHistory->viewport()->mapToGlobal(pos));
	});

	for (const auto &msg : messages) {
		int row = ui->twHistory->rowCount();
		ui->twHistory->insertRow(row);

		auto timestamp_item = new QTableWidgetItem(msg.creationTimestamp().toString("dd.MM.yyyy HH:mm:ss"));
		auto type_item = new QTableWidgetItem(ToastMessage::toastMessageTypeToString(msg.messageType()));
		auto message_item = new QTableWidgetItem(msg.message());

		auto bg_color = ToastMessage::toastMessageTypeToColor(msg.messageType());
		timestamp_item->setBackground(QBrush(bg_color));
		type_item->setBackground(QBrush(bg_color));
		message_item->setBackground(QBrush(bg_color));

		ui->twHistory->setItem(row, 0, timestamp_item);
		ui->twHistory->setItem(row, 1, type_item);
		ui->twHistory->setItem(row, 2, message_item);
	}

	ui->twHistory->resizeColumnsToContents();
}

ToastHistoryDialog::~ToastHistoryDialog()
{
	delete ui;
}

}
