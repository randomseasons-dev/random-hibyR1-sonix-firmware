#include "src/system/ebook/booklib.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/system/db/sqlite3.h"

// See booklib.h.

#define DB_SUBPATH ".local/books"

static char db_root[512];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void booklib_init(const char *sd_root) {
	pthread_mutex_lock(&lock);
	snprintf(db_root, sizeof(db_root), "%s", sd_root ? sd_root : "");
	pthread_mutex_unlock(&lock);
}

// Opens the database and takes the lock; db_done() undoes both. NULL, with the
// lock given back, when there is no card or it cannot be written.
static sqlite3 *db_begin(void) {
	pthread_mutex_lock(&lock);
	char path[600];
	sqlite3 *db = NULL;
	if (db_root[0]) {
		// Without the folder there are no books, or no card: nothing is made on
		// the empty place a card would be.
		struct stat st;
		snprintf(path, sizeof(path), "%s/Ebook", db_root);
		if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
			pthread_mutex_unlock(&lock);
			return NULL;
		}
		snprintf(path, sizeof(path), "%s/.local", db_root);
		mkdir(path, 0755);
		snprintf(path, sizeof(path), "%s/%s", db_root, DB_SUBPATH);
		if (sqlite3_open(path, &db) == SQLITE_OK) {
			char *err = NULL;
			if (sqlite3_exec(db,
							 "PRAGMA cache_size=-64;"
							 "CREATE TABLE IF NOT EXISTS books("
							 " file TEXT PRIMARY KEY,"
							 " size INTEGER NOT NULL DEFAULT 0,"
							 " mtime INTEGER NOT NULL DEFAULT 0,"
							 " title TEXT NOT NULL DEFAULT '',"
							 " author TEXT NOT NULL DEFAULT '',"
							 " series TEXT NOT NULL DEFAULT '',"
							 " number REAL NOT NULL DEFAULT 0,"
							 " added INTEGER NOT NULL DEFAULT 0,"
							 " last_read INTEGER NOT NULL DEFAULT 0,"
							 " percent INTEGER NOT NULL DEFAULT 0,"
							 " chapter INTEGER NOT NULL DEFAULT 0,"
							 " chapters INTEGER NOT NULL DEFAULT 0,"
							 " finished INTEGER NOT NULL DEFAULT 0);" // the time, 0 for not
							 "CREATE TABLE IF NOT EXISTS reading("
							 " day INTEGER NOT NULL,"
							 " file TEXT NOT NULL,"
							 " seconds INTEGER NOT NULL DEFAULT 0,"
							 " pages INTEGER NOT NULL DEFAULT 0,"
							 " PRIMARY KEY(day, file))",
							 NULL, NULL, &err) == SQLITE_OK) {
				return db;
			}
			fprintf(stderr, "books: database refused: %s\n", err ? err : "?");
			sqlite3_free(err);
		}
		sqlite3_close(db);
	}
	pthread_mutex_unlock(&lock);
	return NULL;
}

static void db_done(sqlite3 *db) {
	sqlite3_close(db);
	pthread_mutex_unlock(&lock);
}

static sqlite3_stmt *prepare(sqlite3 *db, const char *sql) {
	sqlite3_stmt *stmt = NULL;
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "books: %s\n", sqlite3_errmsg(db));
		return NULL;
	}
	return stmt;
}

static void finish_write(sqlite3 *db, sqlite3_stmt *stmt) {
	if (sqlite3_step(stmt) != SQLITE_DONE) {
		fprintf(stderr, "books: not written: %s\n", sqlite3_errmsg(db));
	}
	sqlite3_finalize(stmt);
}

static void copy_text(sqlite3_stmt *stmt, int column, char *out, size_t size) {
	const char *text = (const char *)sqlite3_column_text(stmt, column);
	snprintf(out, size, "%s", text ? text : "");
}

#define BOOK_COLUMNS "file, size, mtime, title, author, series, number, added, last_read, percent, chapter, chapters, finished"

static void read_row(sqlite3_stmt *stmt, book_info_t *out) {
	memset(out, 0, sizeof(*out));
	copy_text(stmt, 0, out->file, sizeof(out->file));
	out->size = sqlite3_column_int64(stmt, 1);
	out->mtime = sqlite3_column_int64(stmt, 2);
	copy_text(stmt, 3, out->title, sizeof(out->title));
	copy_text(stmt, 4, out->author, sizeof(out->author));
	copy_text(stmt, 5, out->series, sizeof(out->series));
	out->number = sqlite3_column_double(stmt, 6);
	out->added = sqlite3_column_int64(stmt, 7);
	out->last_read = sqlite3_column_int64(stmt, 8);
	out->percent = sqlite3_column_int(stmt, 9);
	out->chapter = sqlite3_column_int(stmt, 10);
	out->chapters = sqlite3_column_int(stmt, 11);
	out->finished = sqlite3_column_int64(stmt, 12) != 0;
}

bool booklib_each(void (*cb)(const book_info_t *info, void *user), void *user) {
	sqlite3 *db = db_begin();
	if (!db) {
		return false;
	}
	sqlite3_stmt *stmt = prepare(db, "SELECT " BOOK_COLUMNS " FROM books");
	if (stmt) {
		book_info_t info;
		while (sqlite3_step(stmt) == SQLITE_ROW) {
			read_row(stmt, &info);
			cb(&info, user);
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
	return true;
}

bool booklib_get(const char *file, book_info_t *out) {
	memset(out, 0, sizeof(*out));
	sqlite3 *db = db_begin();
	if (!db) {
		return false;
	}
	bool found = false;
	sqlite3_stmt *stmt = prepare(db, "SELECT " BOOK_COLUMNS " FROM books WHERE file = ?1");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, file, -1, SQLITE_STATIC);
		if (sqlite3_step(stmt) == SQLITE_ROW) {
			read_row(stmt, out);
			found = true;
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
	return found;
}

void booklib_index(const book_info_t *info) {
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	sqlite3_stmt *stmt =
		prepare(db, "INSERT INTO books(file, size, mtime, title, author, series, number, added, last_read, percent) "
					"VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
					"ON CONFLICT(file) DO UPDATE SET size = excluded.size, mtime = excluded.mtime, "
					"title = excluded.title, author = excluded.author, series = excluded.series, "
					"number = excluded.number, "
					"added = CASE WHEN books.added = 0 THEN excluded.added ELSE books.added END");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, info->file, -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 2, info->size);
		sqlite3_bind_int64(stmt, 3, info->mtime);
		sqlite3_bind_text(stmt, 4, info->title, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 5, info->author, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 6, info->series, -1, SQLITE_STATIC);
		sqlite3_bind_double(stmt, 7, info->number);
		sqlite3_bind_int64(stmt, 8, info->added);
		sqlite3_bind_int64(stmt, 9, info->last_read);
		sqlite3_bind_int(stmt, 10, info->percent);
		finish_write(db, stmt);
	}
	db_done(db);
}

void booklib_progress(const char *file, const char *title, int percent, int chapter, int chapters) {
	if (!file || !file[0]) {
		return;
	}
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	// A row made here has no size and no time of the file, so the shelf still
	// reads the book once for its author and its series.
	sqlite3_stmt *stmt =
		prepare(db, "INSERT INTO books(file, title, last_read, percent, chapter, chapters) "
					"VALUES(?1, ?2, ?3, ?4, ?5, ?6) "
					"ON CONFLICT(file) DO UPDATE SET last_read = excluded.last_read, percent = excluded.percent, "
					"chapter = excluded.chapter, chapters = excluded.chapters");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, file, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 2, title ? title : "", -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 3, (sqlite3_int64)time(NULL));
		sqlite3_bind_int(stmt, 4, percent);
		sqlite3_bind_int(stmt, 5, chapter);
		sqlite3_bind_int(stmt, 6, chapters);
		finish_write(db, stmt);
	}
	db_done(db);
}

void booklib_set_finished(const char *file, bool finished) {
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	// Finished twice is finished the first time.
	sqlite3_stmt *stmt = prepare(db, finished ? "INSERT INTO books(file, finished) VALUES(?1, ?2) ON CONFLICT(file) DO "
												"UPDATE SET finished = excluded.finished WHERE books.finished = 0"
											  : "UPDATE books SET finished = 0 WHERE file = ?1 AND ?2 = 0");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, file, -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 2, finished ? (sqlite3_int64)time(NULL) : 0);
		finish_write(db, stmt);
	}
	db_done(db);
}

void booklib_start_over(const char *file) {
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	sqlite3_stmt *stmt = prepare(db, "UPDATE books SET finished = 0, percent = 0, chapter = 0 WHERE file = ?1");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, file, -1, SQLITE_STATIC);
		finish_write(db, stmt);
	}
	db_done(db);
}

// Days from 1970-01-01 of a date, by arithmetic: the C library's own way round
// would put the time zone in a second time.
static long day_number(int year, int month, int day) {
	year -= month <= 2;
	long era = year / 400;
	long yoe = year - era * 400;
	long doy = (153L * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

long booklib_today(void) {
	time_t now = time(NULL);
	struct tm local;
	if (!localtime_r(&now, &local)) {
		return (long)(now / 86400);
	}
	return day_number(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

void booklib_log(const char *file, long seconds, long pages) {
	if (!file || !file[0] || (seconds <= 0 && pages <= 0)) {
		return;
	}
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	sqlite3_stmt *stmt = prepare(db, "INSERT INTO reading(day, file, seconds, pages) VALUES(?1, ?2, ?3, ?4) "
									 "ON CONFLICT(day, file) DO UPDATE SET seconds = seconds + excluded.seconds, "
									 "pages = pages + excluded.pages");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, booklib_today());
		sqlite3_bind_text(stmt, 2, file, -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 3, seconds);
		sqlite3_bind_int64(stmt, 4, pages);
		finish_write(db, stmt);
	}
	db_done(db);
}

void booklib_totals(long since, book_totals_t *out) {
	memset(out, 0, sizeof(*out));
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	sqlite3_stmt *stmt = prepare(db, "SELECT SUM(seconds), SUM(pages), MIN(day) FROM reading WHERE day >= ?1");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, since);
		if (sqlite3_step(stmt) == SQLITE_ROW) {
			out->seconds = (long)sqlite3_column_int64(stmt, 0);
			out->pages = (long)sqlite3_column_int64(stmt, 1);
			out->first_day = (long)sqlite3_column_int64(stmt, 2);
		}
		sqlite3_finalize(stmt);
	}

	// The start of the first local day of the period as a time.
	time_t now = time(NULL);
	struct tm local;
	long long from = 0;
	if (since > 0 && localtime_r(&now, &local)) {
		local.tm_hour = local.tm_min = local.tm_sec = 0;
		from = (long long)mktime(&local) - (long long)(booklib_today() - since) * 86400;
	}
	stmt = prepare(db, "SELECT COUNT(*) FROM books WHERE finished > 0 AND finished >= ?1");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, from);
		if (sqlite3_step(stmt) == SQLITE_ROW) {
			out->finished = (long)sqlite3_column_int64(stmt, 0);
		}
		sqlite3_finalize(stmt);
	}

	long today = booklib_today();
	stmt = prepare(db, "SELECT DISTINCT day FROM reading WHERE day <= ?1 ORDER BY day DESC");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, today);
		long expect = today;
		while (sqlite3_step(stmt) == SQLITE_ROW) {
			long day = (long)sqlite3_column_int64(stmt, 0);
			if (out->streak == 0 && day == today - 1) {
				expect = day; // nothing read yet today does not break it
			}
			if (day != expect) {
				break;
			}
			out->streak++;
			expect--;
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
}

void booklib_days(long from, int count, long *seconds) {
	memset(seconds, 0, (size_t)count * sizeof(seconds[0]));
	sqlite3 *db = db_begin();
	if (!db) {
		return;
	}
	sqlite3_stmt *stmt =
		prepare(db, "SELECT day, SUM(seconds) FROM reading WHERE day >= ?1 AND day < ?2 GROUP BY day");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, from);
		sqlite3_bind_int64(stmt, 2, from + count);
		while (sqlite3_step(stmt) == SQLITE_ROW) {
			long i = (long)sqlite3_column_int64(stmt, 0) - from;
			if (i >= 0 && i < count) {
				seconds[i] = (long)sqlite3_column_int64(stmt, 1);
			}
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
}

long booklib_book_seconds(const char *file) {
	sqlite3 *db = db_begin();
	if (!db) {
		return 0;
	}
	long seconds = 0;
	sqlite3_stmt *stmt = prepare(db, "SELECT SUM(seconds) FROM reading WHERE file = ?1");
	if (stmt) {
		sqlite3_bind_text(stmt, 1, file, -1, SQLITE_STATIC);
		if (sqlite3_step(stmt) == SQLITE_ROW) {
			seconds = (long)sqlite3_column_int64(stmt, 0);
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
	return seconds;
}

int booklib_top(long since, book_top_t *rows, int max) {
	sqlite3 *db = db_begin();
	if (!db) {
		return 0;
	}
	int n = 0;
	sqlite3_stmt *stmt =
		prepare(db, "SELECT r.file, COALESCE(b.title, ''), SUM(r.seconds) AS total FROM reading r "
					"LEFT JOIN books b ON b.file = r.file WHERE r.day >= ?1 "
					"GROUP BY r.file HAVING total > 0 ORDER BY total DESC LIMIT ?2");
	if (stmt) {
		sqlite3_bind_int64(stmt, 1, since);
		sqlite3_bind_int(stmt, 2, max);
		while (n < max && sqlite3_step(stmt) == SQLITE_ROW) {
			copy_text(stmt, 0, rows[n].file, sizeof(rows[n].file));
			copy_text(stmt, 1, rows[n].title, sizeof(rows[n].title));
			if (!rows[n].title[0]) {
				// The file's name without its extension.
				size_t len = strlen(rows[n].file);
				int keep = len > 5 && len - 5 < sizeof(rows[n].title) ? (int)(len - 5) : (int)sizeof(rows[n].title) - 1;
				snprintf(rows[n].title, sizeof(rows[n].title), "%.*s", keep, rows[n].file);
			}
			rows[n].seconds = (long)sqlite3_column_int64(stmt, 2);
			n++;
		}
		sqlite3_finalize(stmt);
	}
	db_done(db);
	return n;
}
