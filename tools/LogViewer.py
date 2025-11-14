import sys
import os
import json
from datetime import datetime
from PySide6 import QtWidgets, QtGui, QtCore
import pandas as pd

LOG_LEVEL_COLORS = {
    "DEBUG": QtGui.QColor("gray"),
    "INFO": QtGui.QColor("green"),
    "WARN": QtGui.QColor("orange"),
    "ERROR": QtGui.QColor("red"),
    "FATAL": QtGui.QColor("darkred")
}

class LogTableModel(QtCore.QAbstractTableModel):
    def __init__(self, df):
        super().__init__()
        self._df = df
        self.columns = ["timestamp", "level", "message", "file", "line"]

    def rowCount(self, parent=None):
        return len(self._df)

    def columnCount(self, parent=None):
        return len(self.columns)

    def data(self, index, role):
        if not index.isValid():
            return None
        row = index.row()
        col = index.column()
        col_name = self.columns[col]
        value = self._df.iloc[row][col_name]
        
        if role == QtCore.Qt.DisplayRole:
            if col_name == "timestamp":
                return value.strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]
            return str(value)
        if role == QtCore.Qt.ForegroundRole and col_name == "level":
            return LOG_LEVEL_COLORS.get(value, QtGui.QColor("black"))
        return None

    def headerData(self, section, orientation, role):
        if role == QtCore.Qt.DisplayRole:
            if orientation == QtCore.Qt.Horizontal:
                return self.columns[section].capitalize()
            else:
                return section
        return None

class LogViewer(QtWidgets.QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("JSON Log Viewer")
        self.resize(1200, 600)
        self.df = pd.DataFrame()
        
        # --- Layout ---
        layout = QtWidgets.QVBoxLayout(self)

        # Query input
        query_layout = QtWidgets.QHBoxLayout()
        self.query_edit = QtWidgets.QLineEdit()
        self.query_edit.setPlaceholderText('Enter query, e.g. level == "INFO" and "WAL" in message')
        self.query_edit.textChanged.connect(self.apply_filter)
        query_layout.addWidget(QtWidgets.QLabel("Query:"))
        query_layout.addWidget(self.query_edit)
        
        # Load folder button
        load_btn = QtWidgets.QPushButton("Load Log Folder")
        load_btn.clicked.connect(self.load_folder)
        query_layout.addWidget(load_btn)
        layout.addLayout(query_layout)

        # Table view
        self.table = QtWidgets.QTableView()
        self.table.setSortingEnabled(True)
        layout.addWidget(self.table)

    def load_folder(self):
        folder = QtWidgets.QFileDialog.getExistingDirectory(self, "Select Log Folder")
        if not folder:
            return
        logs = []
        for file_name in sorted(os.listdir(folder)):
            if file_name.endswith(".log") or file_name.endswith(".txt"):
                with open(os.path.join(folder, file_name)) as f:
                    for line in f:
                        try:
                            log = json.loads(line.strip())
                            log["timestamp"] = datetime.fromisoformat(log["timestamp"])
                            logs.append(log)
                        except:
                            pass
        self.df = pd.DataFrame(logs)
        self.df = self.df[["timestamp","level","message","file","line"]]  # reorder
        self.model = LogTableModel(self.df)
        self.proxy_model = QtCore.QSortFilterProxyModel()
        self.proxy_model.setSourceModel(self.model)
        self.proxy_model.setFilterCaseSensitivity(QtCore.Qt.CaseInsensitive)
        self.table.setModel(self.proxy_model)
        self.table.resizeColumnsToContents()

    def apply_filter(self):
        if self.df.empty:
            return
        query = self.query_edit.text().strip()
        if not query:
            self.model._df = self.df
        else:
            try:
                # Kusto-style: allow `and`, `or`, and 'in' for message contains
                df_filtered = self.df.query(query, engine='python')
                self.model._df = df_filtered
            except Exception as e:
                print(f"Query error: {e}")
        self.model.layoutChanged.emit()
        self.table.resizeColumnsToContents()

if __name__ == "__main__":
    app = QtWidgets.QApplication(sys.argv)
    viewer = LogViewer()
    viewer.show()
    sys.exit(app.exec())
