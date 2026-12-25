#ifndef BOOKLIB_H
#define BOOKLIB_H

#include <stdbool.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// What the player knows about the books on the card (R1 fork 1.5.8)
//
// One small database, <card>/.local/books, with two tables: what each book in
// the Ebook folder says about itself and how far it has been read, and how long
// was spent on which book on which day. The first is what the shelf sorts and
// filters by, the second is the reading stats.
//
// A book is named by its file name inside the Ebook folder.
//
// The database is opened for each call and closed at its end, so nothing holds
// a file on the card between two of them: the card can be pulled, exported over
// USB or swapped at any time. Every call is safe from any thread, and with no
// card each of them simply has nothing to say.
//
// Where the reading was left is NOT here: that stays in the reader's config
// file, where it has always been.
// ---------------------------------------------------------------------------

typedef struct {
	char file[256];
	long long size, mtime; // of the file when it was read, to notice a new one
	char title[192];	   // "" when the book could not be opened
	char author[128];
	char series[128];
	double number; // in the series, 0 for none
	long long added;
	long long last_read; // 0 = never opened; 1 = opened, before there were dates
	int percent;
	int chapter, chapters; // counted from 1; 0 when not known
	bool finished;
} book_info_t;

void booklib_init(const char *sd_root);

// Every book known, one call each. False when the database cannot be opened.
bool booklib_each(void (*cb)(const book_info_t *info, void *user), void *user);
bool booklib_get(const char *file, book_info_t *out);

// What a book said when it was opened to be indexed. Keeps the reading side of
// a book that is known already; `percent` and `last_read` count only for one
// that is not.
void booklib_index(const book_info_t *info);

// How far the reading has got, and when.
void booklib_progress(const char *file, const char *title, int percent, int chapter, int chapters);
void booklib_set_finished(const char *file, bool finished);
void booklib_start_over(const char *file);

// Adds time and pages to today.
void booklib_log(const char *file, long seconds, long pages);

// Local days, counted from 1970-01-01.
long booklib_today(void);

typedef struct {
	long seconds;
	long pages;
	long finished;	// books finished
	long streak;	// days in a row up to today, or up to yesterday
	long first_day; // the first day with any reading in the period, 0 for none
} book_totals_t;

// `since` is a day; 0 for everything.
void booklib_totals(long since, book_totals_t *out);
// The seconds read on each of the `count` days starting at `from`.
void booklib_days(long from, int count, long *seconds);
// How long one book was read altogether.
long booklib_book_seconds(const char *file);

typedef struct {
	char file[256];
	char title[192];
	long seconds;
} book_top_t;
int booklib_top(long since, book_top_t *rows, int max);

#endif /* BOOKLIB_H */
