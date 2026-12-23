/* This file is part of Clementine.
   Copyright 2010-2013, David Sansome <me@davidsansome.com>
   Copyright 2010-2011, Paweł Bara <keirangtp@gmail.com>
   Copyright 2010, 2012-2014, John Maguire <john.maguire@gmail.com>
   Copyright 2012-2013, Arnaud Bienner <arnaud.bienner@gmail.com>
   Copyright 2012, Marti Raudsepp <marti@juffo.org>
   Copyright 2013, Andreas <asfa194@gmail.com>
   Copyright 2013, Uwe Klotz <uwe.klotz@gmail.com>
   Copyright 2014, Krzysztof A. Sobiecki <sobkas@gmail.com>
   Copyright 2014, Chocobozzz <djidane14ff@hotmail.fr>

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "database.h"

#include <sqlite3.h>

#include <QCoreApplication>
#include <QDir>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QUrl>
#include <QVariant>
#include <QtDebug>

#include "config.h"
#include "core/application.h"
#include "core/logging.h"
#include "core/strictmode.h"
#include "core/taskmanager.h"
#include "scopedtransaction.h"
#include "utilities.h"

const char* Database::kDatabaseFilename = "clementine.db";
const int Database::kSchemaVersion = 56;
const char* Database::kMagicAllSongsTables = "%allsongstables";

int Database::sNextConnectionId = 1;
QMutex Database::sNextConnectionIdMutex;

Database::Database(Application* app, QObject* parent,
                   const QString& database_name)
    : QObject(parent),
      app_(app),
      injected_database_name_(database_name),
      query_hash_(0),
      startup_schema_version_(-1) {
  setObjectName("Database");
  {
    QMutexLocker l(&sNextConnectionIdMutex);
    connection_id_ = sNextConnectionId++;
  }

  directory_ =
      QDir::toNativeSeparators(Utilities::GetConfigPath(Utilities::Path_Root));

  QMutexLocker l(&mutex_);
  Connect();
}

QSqlDatabase Database::Connect() {
  strict_mode::CheckNotOnGuiThread("Database query",
                                   __builtin_return_address(0));
  QMutexLocker l(&connect_mutex_);

  // Create the directory if it doesn't exist
  if (!QFile::exists(directory_)) {
    QDir dir;
    if (!dir.mkpath(directory_)) {
    }
  }

  const QString connection_id =
      QString("%1_thread_%2")
          .arg(connection_id_)
          .arg(reinterpret_cast<quint64>(QThread::currentThread()));

  // Try to find an existing connection for this thread. One that isn't open
  // is one whose setup failed below, so it's set up again from the start,
  // not just reopened as database() would by default.
  {
    QSqlDatabase existing = QSqlDatabase::database(connection_id, false);
    if (existing.isOpen()) {
      return existing;
    }
  }
  QSqlDatabase::removeDatabase(connection_id);

  QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connection_id);

  if (!injected_database_name_.isNull())
    db.setDatabaseName(injected_database_name_);
  else
    db.setDatabaseName(directory_ + "/" + kDatabaseFilename);

  if (!db.open()) {
    ReportConnectionError(db.lastError());
    return db;
  }

  // Read the schema first. A new connection reads it with its first
  // statement, which needs a shared lock on the file, so that statement fails
  // with "database is locked" while another connection holds an exclusive
  // lock for longer than the busy timeout, as it can while committing. Which
  // statement reads it depends on the SQLite: macOS's 3.54 reads it even for
  // SELECT sqlite_version(), Ubuntu 24.04's 3.45 only for one that names a
  // table. So give up on this connection here, where it's clear why, and the
  // next Connect() on this thread sets it up again.
  int table_count = 0;
  {
    QSqlQuery tables_query(
        "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table'", db);
    if (!tables_query.next()) {
      ReportConnectionError(tables_query.lastError());
      db.close();
      return db;
    }
    table_count = tables_query.value(0).toInt();
  }

  {
    // Library search used FTS3 tables with a tokenizer of our own, registered
    // as "unicode". Search now uses FTS5 with SQLite's own unicode61, but a
    // database from before schema 55 still has those FTS3 tables, and SQLite
    // can't even drop them without a tokenizer of that name. So the name
    // stays registered, for SQLite's unicode61 FTS3 tokenizer.
    //
    // That's done below by calling the SQLite we link against on
    // the connection Qt's driver opened, so the driver has to be using that
    // same SQLite. A Qt built with its own copy of SQLite (configured without
    // -system-sqlite) usually has a different version, so catch that here
    // rather than hand its connection to a library that doesn't own it.
    QString driver_sqlite_version;
    {
      QSqlQuery version_query("SELECT sqlite_version()", db);
      if (!version_query.next()) {
        // That's a connection that doesn't work, not a different SQLite.
        ReportConnectionError(version_query.lastError());
        db.close();
        return db;
      }
      driver_sqlite_version = version_query.value(0).toString();
    }
    if (driver_sqlite_version != QLatin1String(sqlite3_libversion())) {
      qLog(Fatal) << "Qt's SQLite driver uses SQLite" << driver_sqlite_version
                  << "but Clementine is linked against SQLite"
                  << sqlite3_libversion()
                  << "- Qt must be built to use the system SQLite";
    }

#ifdef SQLITE_DBCONFIG_ENABLE_FTS3_TOKENIZER
    // In case sqlite>=3.12 is compiled without -DSQLITE_ENABLE_FTS3_TOKENIZER
    // (generally a good idea due to security reasons) the fts3 support should
    // be enabled explicitly. see
    // https://github.com/clementine-player/Clementine/issues/5297
    //
    // See
    // https://www.sqlite.org/fts3.html#custom_application_defined_tokenizers
    QVariant v = db.driver()->handle();
    if (v.isValid() && qstrcmp(v.typeName(), "sqlite3*") == 0) {
      sqlite3* handle = *static_cast<sqlite3**>(v.data());
      if (!handle ||
          sqlite3_db_config(handle, SQLITE_DBCONFIG_ENABLE_FTS3_TOKENIZER, 1,
                            nullptr) != SQLITE_OK) {
        qLog(Fatal) << "Failed to enable FTS3 tokenizer";
      }
    }
#endif

    // Register "unicode" as another name for the built-in unicode61
    // tokenizer. Without it, the FTS3 tables of a database from before
    // schema 55 can't be dropped to make way for FTS5 ones. The tokenizer is
    // passed as a bound parameter, not a nested fts3_tokenizer() call,
    // because Apple's SQLite accepts it no other way. The names are bound
    // too: SQLite only hands out a tokenizer to a bound name when the
    // connection hasn't enabled fts3_tokenizer(), which on macOS it hasn't.
    QSqlQuery get_fts_tokenizer(db);
    get_fts_tokenizer.prepare("SELECT fts3_tokenizer(:name)");
    get_fts_tokenizer.bindValue(":name", "unicode61");
    QSqlQuery set_fts_tokenizer(db);
    if (get_fts_tokenizer.exec() && get_fts_tokenizer.next()) {
      set_fts_tokenizer.prepare("SELECT fts3_tokenizer(:name, :tokenizer)");
      set_fts_tokenizer.bindValue(":name", "unicode");
      set_fts_tokenizer.bindValue(":tokenizer",
                                  get_fts_tokenizer.value(0).toByteArray());
      set_fts_tokenizer.exec();
    }
    if (get_fts_tokenizer.lastError().isValid() ||
        set_fts_tokenizer.lastError().isValid() ||
        !set_fts_tokenizer.isActive()) {
      qLog(Fatal) << "Couldn't register the unicode FTS3 tokenizer:"
                  << get_fts_tokenizer.lastError()
                  << set_fts_tokenizer.lastError();
    }
    // Implicit invocation of ~QSqlQuery() when leaving the scope
    // to release any remaining database locks!
  }

  if (table_count == 0) {
    // Set up initial schema
    qLog(Info) << "Creating initial database schema";
    UpdateDatabaseSchema(0, db);
  }

  // Snapshot attached_databases_ so the leaf lock isn't held across SQL
  // queries and concurrent attach/detach calls can't invalidate iteration.
  QMap<QString, AttachedDatabase> attached_dbs_copy;
  {
    QMutexLocker l(&attached_databases_mutex_);
    attached_dbs_copy = attached_databases_;
  }
  for (const QString& key : attached_dbs_copy.keys()) {
    QString filename = attached_dbs_copy[key].filename_;

    if (!injected_database_name_.isNull()) filename = injected_database_name_;

    // Attach the db
    QSqlQuery q(db);
    q.prepare("ATTACH DATABASE :filename AS :alias");
    q.bindValue(":filename", filename);
    q.bindValue(":alias", key);
    if (!q.exec()) {
      qFatal("Couldn't attach external database '%s'",
             key.toLatin1().constData());
    }
  }

  if (startup_schema_version_ == -1) {
    UpdateMainSchema(&db);
  }

  // We might have to initialise the schema in some attached databases now, if
  // they were deleted and don't match up with the main schema version.
  for (const QString& key : attached_dbs_copy.keys()) {
    if (attached_dbs_copy[key].is_temporary_ &&
        attached_dbs_copy[key].schema_.isEmpty())
      continue;
    // Find out if there are any tables in this database
    QSqlQuery q(db);
    q.prepare(QString("SELECT ROWID FROM %1.sqlite_master"
                      " WHERE type='table'")
                  .arg(key));
    if (!q.exec() || !q.next()) {
      q.finish();
      ExecSchemaCommandsFromFile(db, attached_dbs_copy[key].schema_, 0);
    }
  }

  return db;
}

void Database::ReportConnectionError(const QSqlError& error) {
  qLog(Error) << "Couldn't set up a database connection:" << error;
  if (app_) app_->AddError("Database: " + error.text());
}

void Database::UpdateMainSchema(QSqlDatabase* db) {
  // Get the database's schema version
  int schema_version = 0;
  {
    QSqlQuery q("SELECT version FROM schema_version", *db);
    if (q.next()) schema_version = q.value(0).toInt();
    // Implicit invocation of ~QSqlQuery() when leaving the scope
    // to release any remaining database locks!
  }

  startup_schema_version_ = schema_version;

  if (schema_version > kSchemaVersion) {
    qLog(Warning) << "The database schema (version" << schema_version
                  << ") is newer than I was expecting";
    return;
  }
  if (schema_version < kSchemaVersion) {
    // Update the schema
    for (int v = schema_version + 1; v <= kSchemaVersion; ++v) {
      UpdateDatabaseSchema(v, *db);
    }
  }
}

void Database::RecreateAttachedDb(const QString& database_name) {
  // Release attached_databases_mutex_ before locking mutex_ to preserve leaf
  // lock ordering (mutex_ -> connect_mutex_ -> attached_databases_mutex_).
  QString filename;
  {
    QMutexLocker l(&attached_databases_mutex_);
    if (!attached_databases_.contains(database_name)) {
      qLog(Warning) << "Attached database does not exist:" << database_name;
      return;
    }
    filename = attached_databases_[database_name].filename_;
  }

  QMutexLocker l(&mutex_);
  {
    QSqlDatabase db(Connect());

    QSqlQuery q(db);
    q.prepare("DETACH DATABASE :alias");
    q.bindValue(":alias", database_name);
    if (!q.exec()) {
      qLog(Warning) << "Failed to detach database" << database_name;
      return;
    }

    if (!QFile::remove(filename)) {
      qLog(Warning) << "Failed to remove file" << filename;
    }
  }

  // We can't just re-attach the database now because it needs to be done for
  // each thread.  Close all the database connections, so each thread will
  // re-attach it when they next connect.
  for (const QString& name : QSqlDatabase::connectionNames()) {
    QSqlDatabase::removeDatabase(name);
  }
}

void Database::AttachDatabase(const QString& database_name,
                              const AttachedDatabase& database) {
  QMutexLocker l(&attached_databases_mutex_);
  attached_databases_[database_name] = database;
}

void Database::AttachDatabaseOnDbConnection(const QString& database_name,
                                            const AttachedDatabase& database,
                                            QSqlDatabase& db) {
  AttachDatabase(database_name, database);

  // Attach the db
  QSqlQuery q(db);
  q.prepare("ATTACH DATABASE :filename AS :alias");
  q.bindValue(":filename", database.filename_);
  q.bindValue(":alias", database_name);
  if (!q.exec()) {
    qFatal("Couldn't attach external database '%s'",
           database_name.toLatin1().constData());
  }
}

void Database::DetachDatabase(const QString& database_name) {
  QMutexLocker lock(&mutex_);
  {
    QSqlDatabase db(Connect());

    QSqlQuery q(db);
    q.prepare("DETACH DATABASE :alias");
    q.bindValue(":alias", database_name);
    if (!q.exec()) {
      qLog(Warning) << "Failed to detach database" << database_name;
      return;
    }
  }

  // Remove from attached_databases_ only after DETACH succeeds, keeping
  // attached_databases_mutex_ as a leaf lock after Connect() completes.
  QMutexLocker l(&attached_databases_mutex_);
  attached_databases_.remove(database_name);
}

void Database::UpdateDatabaseSchema(int version, QSqlDatabase& db) {
  QString filename;
  if (version == 0)
    filename = ":/schema/schema.sql";
  else
    filename = QString(":/schema/schema-%1.sql").arg(version);

  if (version == 55) {
    ScopedTransaction t(&db);
    RebuildFtsTablesWithFts5(&db);
    qLog(Debug) << "Applying database schema update" << version << "from"
                << filename;
    ExecSchemaCommandsFromFile(db, filename, version - 1, true);
    t.Commit();
  } else if (version == 31) {
    // This version used to do a bad job of converting filenames in the songs
    // table to file:// URLs.  Now we do it properly here instead.
    ScopedTransaction t(&db);

    UrlEncodeFilenameColumn("songs", db);
    UrlEncodeFilenameColumn("playlist_items", db);

    for (const QString& table : db.tables()) {
      if (table.startsWith("device_") && table.endsWith("_songs")) {
        UrlEncodeFilenameColumn(table, db);
      }
    }
    qLog(Debug) << "Applying database schema update" << version << "from"
                << filename;
    ExecSchemaCommandsFromFile(db, filename, version - 1, true);
    t.Commit();
  } else {
    qLog(Debug) << "Applying database schema update" << version << "from"
                << filename;
    ExecSchemaCommandsFromFile(db, filename, version - 1);
  }
}

void Database::RebuildFtsTablesWithFts5(QSqlDatabase* db) {
  // Each songs table has an FTS table beside it: songs has songs_fts,
  // magnatune_songs has magnatune_songs_fts, and device_1_songs has
  // device_1_fts. Find them all from the schema rather than listing them, so
  // that every device and service table is caught.
  QStringList fts_tables;
  {
    QSqlQuery q(
        "SELECT name FROM sqlite_master WHERE type = 'table'"
        " AND sql LIKE 'CREATE VIRTUAL TABLE%USING fts3%'",
        *db);
    while (q.next()) fts_tables << q.value(0).toString();
  }
  const QStringList tables = db->tables();
  // The columns as they are at schema 55, which later schema changes alter
  // in their own steps.
  const QString fts_columns =
      "ftstitle, ftsalbum, ftsartist, ftsalbumartist, ftscomposer,"
      " ftsperformer, ftsgrouping, ftsgenre, ftscomment, ftsyear";

  for (const QString& fts_table : fts_tables) {
    QString songs_table = fts_table;
    songs_table.chop(QString("_fts").length());
    if (songs_table.startsWith("device_") && !songs_table.endsWith("_songs")) {
      songs_table += "_songs";
    }

    qLog(Info) << "Rebuilding" << fts_table << "with FTS5 from" << songs_table;
    QSqlQuery drop(db->exec(QString("DROP TABLE %1").arg(fts_table)));
    if (CheckErrors(drop)) qFatal("Unable to update music library database");

    QSqlQuery create(
        db->exec(QString("CREATE VIRTUAL TABLE %1 USING fts5(%2,"
                         " tokenize = 'unicode61 remove_diacritics 2')")
                     .arg(fts_table, fts_columns)));
    if (CheckErrors(create)) qFatal("Unable to update music library database");

    if (!tables.contains(songs_table)) {
      qLog(Warning) << "No songs table" << songs_table << "for" << fts_table;
      continue;
    }
    QSqlQuery fill(db->exec(
        QString("INSERT INTO %1 (ROWID, %2)"
                " SELECT ROWID, title, album, artist, albumartist, composer,"
                " performer, grouping, genre, comment, year FROM %3")
            .arg(fts_table, fts_columns, songs_table)));
    if (CheckErrors(fill)) qFatal("Unable to update music library database");
  }
}

void Database::UrlEncodeFilenameColumn(const QString& table, QSqlDatabase& db) {
  QSqlQuery select(db);
  select.prepare(QString("SELECT ROWID, filename FROM %1").arg(table));
  QSqlQuery update(db);
  update.prepare(
      QString("UPDATE %1 SET filename=:filename WHERE ROWID=:id").arg(table));
  select.exec();
  if (CheckErrors(select)) return;
  while (select.next()) {
    const int rowid = select.value(0).toInt();
    const QString filename = select.value(1).toString();

    if (filename.isEmpty() || filename.contains("://")) {
      continue;
    }

    const QUrl url = QUrl::fromLocalFile(filename);

    update.bindValue(":filename", url.toEncoded());
    update.bindValue(":id", rowid);
    update.exec();
    CheckErrors(update);
  }
}

void Database::ExecSchemaCommandsFromFile(QSqlDatabase& db,
                                          const QString& filename,
                                          int schema_version,
                                          bool in_transaction) {
  // Open and read the database schema
  QFile schema_file(filename);
  if (!schema_file.open(QIODevice::ReadOnly))
    qFatal("Couldn't open schema file %s", filename.toUtf8().constData());
  ExecSchemaCommands(db, QString::fromUtf8(schema_file.readAll()),
                     schema_version, in_transaction);
}

void Database::ExecSchemaCommands(QSqlDatabase& db, const QString& schema,
                                  int schema_version, bool in_transaction) {
  // Run each command. Normalize line endings first regardless of what this
  // string's actual source was (a checked-out file, in practice) - the "\n\n"
  // below won't match a "\r\n\r\n", which silently glues every statement in
  // the file into a single multi-statement command that Qt's SQLite driver
  // then refuses to execute at all.
  QString normalized_schema = schema;
  normalized_schema.replace("\r\n", "\n");
  const QStringList commands(
      normalized_schema.split(QRegularExpression("; *\n\n")));

  // We don't want this list to reflect possible DB schema changes
  // so we initialize it before executing any statements.
  // If no outer transaction is provided the song tables need to
  // be queried before beginning an inner transaction! Otherwise
  // DROP TABLE commands on song tables may fail due to database
  // locks.
  const QStringList song_tables(SongsTables(db, schema_version));

  if (!in_transaction) {
    ScopedTransaction inner_transaction(&db);
    ExecSongTablesCommands(db, song_tables, commands);
    inner_transaction.Commit();
  } else {
    ExecSongTablesCommands(db, song_tables, commands);
  }
}

void Database::ExecSongTablesCommands(QSqlDatabase& db,
                                      const QStringList& song_tables,
                                      const QStringList& commands) {
  for (const QString& command : commands) {
    // There are now lots of "songs" tables that need to have the same schema:
    // songs, magnatune_songs, and device_*_songs.  We allow a magic value
    // in the schema files to update all songs tables at once.
    if (command.contains(kMagicAllSongsTables)) {
      for (const QString& table : song_tables) {
        // Another horrible hack: device songs tables don't have matching _fts
        // tables, so if this command tries to touch one, ignore it.
        if (table.startsWith("device_") &&
            command.contains(QString(kMagicAllSongsTables) + "_fts")) {
          continue;
        }

        qLog(Info) << "Updating" << table << "for" << kMagicAllSongsTables;
        QString new_command(command);
        new_command.replace(kMagicAllSongsTables, table);
        QSqlQuery query(db.exec(new_command));
        if (CheckErrors(query))
          qFatal("Unable to update music library database");
      }
    } else {
      QSqlQuery query(db.exec(command));
      if (CheckErrors(query)) qFatal("Unable to update music library database");
    }
  }
}

QStringList Database::SongsTables(QSqlDatabase& db, int schema_version) const {
  QStringList ret;

  // look for the tables in the main db
  for (const QString& table : db.tables()) {
    if (table == "songs" || table.endsWith("_songs")) ret << table;
  }

  // Copy keys before querying so attached_databases_mutex_ stays a leaf lock.
  QStringList attached_keys;
  {
    QMutexLocker l(&attached_databases_mutex_);
    attached_keys = attached_databases_.keys();
  }
  for (const QString& key : attached_keys) {
    QSqlQuery q(db);
    // Parenthesize the OR: SQL AND binds tighter than OR, which otherwise
    // matched non-table sqlite_master rows (indexes/views) ending in "songs".
    q.prepare(
        QString("SELECT NAME FROM %1.sqlite_master"
                " WHERE type='table' AND (name='songs' OR name LIKE '%songs')")
            .arg(key));
    if (q.exec()) {
      while (q.next()) {
        QString tab_name = key + "." + q.value(0).toString();
        ret << tab_name;
      }
    }
  }

  if (schema_version > 29) {
    // The playlist_items table became a songs table in version 29.
    ret << "playlist_items";
  }

  return ret;
}

bool Database::CheckErrors(const QSqlQuery& query) {
  QSqlError last_error = query.lastError();
  if (last_error.isValid()) {
    qLog(Error) << "db error: " << last_error;
    qLog(Error) << "faulty query: " << query.lastQuery();
    qLog(Error) << "bound values: " << query.boundValues();

    return true;
  }

  return false;
}

bool Database::IntegrityCheck(QSqlDatabase db) {
  qLog(Debug) << "Starting database integrity check";
  int task_id = app_->task_manager()->StartTask(tr("Integrity check"));

  bool ok = false;
  bool error_reported = false;
  // Ask for 10 error messages at most.
  QSqlQuery q("PRAGMA integrity_check(10)", db);
  while (q.next()) {
    QString message = q.value(0).toString();

    // If no errors are found, a single row with the value "ok" is returned
    if (message == "ok") {
      ok = true;
      break;
    } else {
      if (!error_reported) {
        app_->AddError(
            tr("Database corruption detected. Please read "
               "https://github.com/clementine-player/Clementine/wiki/"
               "Database-Corruption "
               "for instructions on how to recover your database"));
      }
      app_->AddError("Database: " + message);
      error_reported = true;
    }
  }

  app_->task_manager()->SetTaskFinished(task_id);

  return ok;
}

void Database::DoBackup() {
  QSqlDatabase db(this->Connect());

  // Before we overwrite anything, make sure the database is not corrupt
  QMutexLocker l(&mutex_);
  const bool ok = IntegrityCheck(db);

  if (ok) {
    BackupFile(db.databaseName());
  }
}

bool Database::OpenDatabase(const QString& filename,
                            sqlite3** connection) const {
  int ret = sqlite3_open(filename.toUtf8(), connection);
  if (ret != 0) {
    if (*connection) {
      const char* error_message = sqlite3_errmsg(*connection);
      qLog(Error) << "Failed to open database for backup:" << filename
                  << error_message;
    } else {
      qLog(Error) << "Failed to open database for backup:" << filename;
    }
    return false;
  }
  return true;
}

void Database::BackupFile(const QString& filename) {
  qLog(Debug) << "Starting database backup";
  QString dest_filename = QString("%1.bak").arg(filename);
  const int task_id =
      app_->task_manager()->StartTask(tr("Backing up database"));

  sqlite3* source_connection = nullptr;
  sqlite3* dest_connection = nullptr;

  auto cleanup = qScopeGuard([&] {
    // Harmless to call sqlite3_close() with a nullptr pointer.
    sqlite3_close(source_connection);
    sqlite3_close(dest_connection);
    app_->task_manager()->SetTaskFinished(task_id);
  });

  bool success = OpenDatabase(filename, &source_connection);
  if (!success) {
    return;
  }

  success = OpenDatabase(dest_filename, &dest_connection);
  if (!success) {
    return;
  }

  sqlite3_backup* backup =
      sqlite3_backup_init(dest_connection, "main", source_connection, "main");
  if (!backup) {
    const char* error_message = sqlite3_errmsg(dest_connection);
    qLog(Error) << "Failed to start database backup:" << error_message;
    return;
  }

  int ret = SQLITE_OK;
  int busy_retries = 0;
  constexpr int kMaxBusyRetries = 100;
  do {
    ret = sqlite3_backup_step(backup, 16);
    const int page_count = sqlite3_backup_pagecount(backup);
    app_->task_manager()->SetTaskProgress(
        task_id, page_count - sqlite3_backup_remaining(backup), page_count);
    // Retry transient contention from other connections; reset on progress
    // so large DBs only abort after kMaxBusyRetries consecutive stalls.
    if (ret == SQLITE_BUSY || ret == SQLITE_LOCKED) {
      if (++busy_retries > kMaxBusyRetries) break;
      sqlite3_sleep(50);
    } else {
      busy_retries = 0;
    }
  } while (ret == SQLITE_OK || ret == SQLITE_BUSY || ret == SQLITE_LOCKED);

  if (ret != SQLITE_DONE) {
    qLog(Error) << "Database backup failed with sqlite code:" << ret;
  }

  sqlite3_backup_finish(backup);
}
