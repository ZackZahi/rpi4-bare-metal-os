// sh.c - The shell: reads commands, and runs programs
//
// The kernel starts it after boot, and again if it stops. It is a normal program,
// so you can also run it inside itself, and "exit" goes back to the first one. It
// can also run a script, which is a file with commands:
//   sh FILE ARGUMENTS      or just the name of the file, if it starts with "#!"
//   sh -c "COMMANDS"
//   sh < FILE              or PROGRAM | sh
//
// A line of commands goes through these steps:
//   1. split_line() cuts it into words and signs, such as | and >
//   2. check_line() finds mistakes, before anything has run
//   3. run_line() runs the commands between ; && || and & one by one
//   4. parse_pipeline() fills in $1, * and so on, and removes the quotes
//   5. run_pipeline() connects the programs, starts them, and waits
//
// While it waits at its prompt, Ctrl+C is a key that cancels the line
// (catch_ctrl_c()). While programs run, Ctrl+C stops those, but not the shell
// (SPAWN_SURVIVE). A shell that runs a script does neither, so Ctrl+C stops all of it.

#include "user.h"

#define LINE_MAX     200                // What you can type. All of the history has to
                                        // fit in a pipe, for "history | grep x &"
#define SCRIPT_MAX   1024               // The longest line in a script
#define MAX_TOKENS   256
#define MAX_WORDS    256                // In commands that are connected by pipes
#define MAX_STAGES   8                  // Commands connected by pipes
#define EXPANDED_MAX 4096               // The same as the kernel's limit for arguments
#define HISTORY_SIZE 16
#define MAX_JOBS     16                 // The kernel doesn't let us have more either
#define MAX_ENTRIES  128                // Files in a folder

static int interactive;                 // Is there a user who types the commands?
static int status;                      // How the last command ended: 0 is good ($?)
static char *const *script_args;        // $0, $1 and so on
static int script_arg_count;

static dir_entry_t entries[MAX_ENTRIES];        // For list_folder()

// Returns how many entries there are, 0 if it isn't a folder
static int list_folder(const char *path) {
    long count = list_dir(path, entries, MAX_ENTRIES);
    return count < 0 ? 0 : count > MAX_ENTRIES ? MAX_ENTRIES : count;
}

static void copy_text(char *dst, const char *src, unsigned long size) {
    while (size-- > 1 && *src) *dst++ = *src++;
    *dst = '\0';
}

// ---- Prompt ----

static void print_prompt(void) {
    char path[DIR_PATH_MAX];
    if (get_dir(path, sizeof(path)) < 0) {
        print_error("sh: this folder was deleted, going to /\n");
        change_dir("/");
        get_dir(path, sizeof(path));
    }
    printf("rpi4:%s> ", path);
}

// ---- History ----

static char history[HISTORY_SIZE][LINE_MAX];
static int history_count;               // Including those that were overwritten

// back: 1 is the last command, 2 the one before that. Returns 0 if there is none.
static const char *history_get(int back) {
    if (back < 1 || back > history_count || back > HISTORY_SIZE) return 0;
    return history[(history_count - back) % HISTORY_SIZE];
}

static void history_add(const char *command) {
    const char *last = history_get(1);
    if (command[0] == '\0' || (last && str_equal(last, command))) return;
    copy_text(history[history_count++ % HISTORY_SIZE], command, LINE_MAX);
}

static void show_history(void) {
    int first = history_count > HISTORY_SIZE ? history_count - HISTORY_SIZE : 0;
    for (int i = first; i < history_count; i++)
        printf("%-4d%s\n", i + 1, history[i % HISTORY_SIZE]);
}

// ---- Line editor ----

static struct {
    char text[LINE_MAX];
    int length;
    int cursor;                         // 0 = on the first character
} line;

// Move the cursor, on the screen too
static void move_to(int position) {
    char out[LINE_MAX];
    int n = 0;
    while (line.cursor > position) { out[n++] = '\b'; line.cursor--; }
    while (line.cursor < position) out[n++] = line.text[line.cursor++];
    write_all(FD_OUTPUT, out, n);
}

// Print the text from the cursor on again, after a change. erase: how many
// characters longer it was before.
static void redraw(int erase) {
    char out[2 * LINE_MAX];
    int n = 0;
    for (int i = line.cursor; i < line.length; i++) out[n++] = line.text[i];
    for (int i = 0; i < erase; i++) out[n++] = ' ';
    for (int back = n; back > 0; back--) out[n++] = '\b';
    write_all(FD_OUTPUT, out, n);
}

static void insert(char c) {
    if (line.length == LINE_MAX - 1) return;
    for (int i = line.length; i > line.cursor; i--) line.text[i] = line.text[i - 1];
    line.text[line.cursor] = c;
    line.length++;
    write_all(FD_OUTPUT, &c, 1);
    line.cursor++;
    if (line.cursor < line.length) redraw(0);
}

// Delete the character under the cursor
static void delete(void) {
    if (line.cursor == line.length) return;
    line.length--;
    for (int i = line.cursor; i < line.length; i++) line.text[i] = line.text[i + 1];
    redraw(1);
}

static void replace_line(const char *text) {
    move_to(0);
    int old_length = line.length;
    copy_text(line.text, text, LINE_MAX);
    line.length = str_len(line.text);
    redraw(old_length > line.length ? old_length - line.length : 0);
    move_to(line.length);
}

// ---- Tab completion ----

// Commands that are part of the shell. The others are programs in /bin.
static const char *const builtins[] = {
    "cd", "clear", "exit", "help", "history", "kill", "ps", "pwd", "run", "wait", 0
};

static int is_builtin(const char *name) {
    for (int i = 0; builtins[i]; i++)
        if (str_equal(builtins[i], name)) return 1;
    return 0;
}

static int is_sign(char c) {
    return c == '|' || c == '&' || c == ';' || c == '<' || c == '>';
}

static int starts_with(const char *text, const char *start) {
    while (*start)
        if (*text++ != *start++) return 0;
    return 1;
}

// Finish the word before the cursor as far as possible, or list what it can still
// become: a command if it is the first word, and a file or folder otherwise
static void complete(void) {
    if (line.length == 0 || line.cursor != line.length) return;
    line.text[line.length] = '\0';

    int start = line.length;
    while (start > 0 && line.text[start - 1] != ' ' && !is_sign(line.text[start - 1])) start--;
    int before = start;
    while (before > 0 && line.text[before - 1] == ' ') before--;
    char sign = before > 0 ? line.text[before - 1] : ';';
    int is_command = sign == ';' || sign == '|' || sign == '&';

    // The part up to the last '/' is the folder to look in
    char folder[LINE_MAX];
    int name = start;
    for (int i = start; i < line.length; i++)
        if (line.text[i] == '/') name = i + 1;
    if (name > start) is_command = 0;
    copy_text(folder, line.text + start, name - start + 1);
    if (is_command && start == line.length) return;     // That would list everything

    const char *prefix = line.text + name;
    static const char *matches[MAX_ENTRIES + sizeof(builtins) / sizeof(builtins[0])];
    int count = 0, last_is_dir = 0;
    if (is_command)
        for (int i = 0; builtins[i]; i++)
            if (starts_with(builtins[i], prefix)) matches[count++] = builtins[i];
    int entry_count = list_folder(is_command ? "/bin" : name > start ? folder : ".");
    for (int i = 0; i < entry_count; i++) {
        if (!starts_with(entries[i].name, prefix)) continue;
        matches[count++] = entries[i].name;
        last_is_dir = entries[i].is_dir;
    }
    if (count == 0) return;

    // Add what they all have in common
    int typed = line.length - name, added = 0;
    while (1) {
        char c = matches[0][typed + added];
        for (int i = 1; i < count; i++)
            if (matches[i][typed + added] != c) c = '\0';
        if (c == '\0') break;
        insert(c);
        added++;
    }
    if (count == 1) {
        insert(last_is_dir ? '/' : ' ');
    } else if (added == 0) {
        printf("\n");
        for (int i = 0; i < count; i++) printf("  %s\n", matches[i]);
        print_prompt();
        line.cursor = 0;
        move_to(line.length);
    }
}

// ---- Reading a command ----

static int next_key(void) {
    int key = read_key();
    if (key < 0) {
        print_error("sh: can't read the keyboard in the background\n");
        exit(1);
    }
    return key;
}

// The arrows and some other keys arrive as several: Escape, '[' and a letter, or
// a number and '~'. Returns the letter, the digit, or 0 if it is something else.
static int read_escape(void) {
    int kind = next_key();
    if (kind == 'O') next_key();        // F1 to F4
    if (kind != '[') return 0;
    int first = next_key();
    if (first < '0' || first > '9') return first;
    int key, length = 1;
    while ((key = next_key()) >= '0' && key <= ';') length++;
    return key == '~' && length == 1 ? first : 0;
}

// Let the user edit a line. It is in line.text afterwards.
static void read_command(void) {
    line.length = 0;
    line.cursor = 0;
    int back = 0;                       // Which command from the history we show
    char typed[LINE_MAX];               // What was there before that

    while (1) {
        int key = next_key();
        if (key == '\x1B') {
            key = read_escape();
            if (key == 'A' && history_get(back + 1)) {
                if (back == 0) {
                    line.text[line.length] = '\0';
                    copy_text(typed, line.text, LINE_MAX);
                }
                replace_line(history_get(++back));
            } else if (key == 'B' && back > 0) {
                back--;
                replace_line(back > 0 ? history_get(back) : typed);
            } else if (key == 'C' && line.cursor < line.length) {
                move_to(line.cursor + 1);
            } else if (key == 'D' && line.cursor > 0) {
                move_to(line.cursor - 1);
            } else if (key == 'H' || key == '1') {      // Home
                move_to(0);
            } else if (key == 'F' || key == '4') {      // End
                move_to(line.length);
            } else if (key == '3') {                    // Delete
                delete();
            }
            continue;
        }

        if (key == '\r' || key == '\n') {
            move_to(line.length);
            line.text[line.length] = '\0';
            printf("\n");
            return;
        } else if (key == KEY_CTRL_C) {
            line.text[0] = '\0';
            printf("^C\n");
            return;
        } else if (key == 0x7F || key == 0x08) {        // Backspace
            if (line.cursor > 0) {
                move_to(line.cursor - 1);
                delete();
            }
        } else if (key == 0x15) {                       // Ctrl+U
            replace_line("");
        } else if (key == 0x01) {                       // Ctrl+A
            move_to(0);
        } else if (key == 0x05) {                       // Ctrl+E
            move_to(line.length);
        } else if (key == 0x0C) {                       // Ctrl+L
            int cursor = line.cursor;
            printf("\033[2J\033[H");
            print_prompt();
            line.cursor = 0;
            move_to(line.length);
            move_to(cursor);
        } else if (key == '\t') {
            complete();
        } else if (key >= 32 && key < 127) {
            insert(key);
        }
    }
}

// ---- Words and signs ----

typedef enum {
    WORD,           // Still with its quotes
    GROUP,          // ( commands ), without the brackets
    ERRORS_TOO,     // 2>&1
    PIPE,           // |
    TO_FILE,        // >
    ADD_TO_FILE,    // >>
    ERRORS_TO_FILE, // 2>
    FROM_FILE,      // <
    NEXT,           // ;
    AND,            // &&
    OR,             // ||
    BACKGROUND,     // &
    END
} token_type_t;

static struct {
    token_type_t type;
    const char *text;       // Of a WORD or GROUP
} tokens[MAX_TOKENS + 1];

// Skip one character, or a part in quotes, or a \ and what is after it
static const char *skip_piece(const char *s) {
    if (*s == '\\' && s[1]) return s + 2;
    if (*s != '"' && *s != '\'') return s + 1;
    char quote = *s++;
    while (*s && *s != quote) s += quote == '"' && *s == '\\' && s[1] ? 2 : 1;
    return *s ? s + 1 : 0;      // 0 if the quote is not closed
}

// Returns 0, or what is wrong
static const char *split_line(const char *s) {
    static const struct { const char *text; token_type_t type; } signs[] = {
        { "||", OR }, { "|", PIPE }, { "2>&1", ERRORS_TOO }, { "&&", AND }, { "&", BACKGROUND }, { ";", NEXT }, { "\n", NEXT },
        { ">>", ADD_TO_FILE }, { ">", TO_FILE }, { "2>", ERRORS_TO_FILE }, { "<", FROM_FILE }
    };
    // Every word gets a 0 at the end. The character after it isn't copied, or it is a
    // sign that follows directly, so twice the size is always enough.
    // The longest one comes from "sh -c".
    static char text[2 * EXPANDED_MAX];
    char *out = text;
    int count = 0;

    while (1) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || starts_with(s, "\\\n"))
            s += *s == '\\' ? 2 : 1;                // \ before the end of a line joins two lines
        if (*s == '#')                              // A comment
            while (*s && *s != '\n') s++;
        if (*s == '\0') break;
        // "sh -c" can get several lines. After "|" or ";", or at the start, it means nothing.
        if (*s == '\n' && (count == 0 || tokens[count - 1].type == PIPE || tokens[count - 1].type >= NEXT)) {
            s++;
            continue;
        }
        if (count == MAX_TOKENS) return "this line has too many words";

        token_type_t type = WORD;
        for (unsigned int i = 0; i < sizeof(signs) / sizeof(signs[0]) && type == WORD; i++) {
            if (!starts_with(s, signs[i].text)) continue;
            type = signs[i].type;
            s += str_len(signs[i].text);
        }
        tokens[count].type = type;
        tokens[count++].text = out;
        if (type != WORD) continue;

        const char *end = s;
        if (*s == '(') {
            tokens[count - 1].type = GROUP;
            for (int depth = 1; depth > 0; ) {
                if (!(end = skip_piece(end))) return "a quote is not closed";
                if (*end == '\0') return "a ( is not closed";
                if (*end == '(') depth++;
                if (*end == ')') depth--;
            }
            for (s++; s < end; ) *out++ = *s++;
            s++;
        } else {
            while (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n' && !is_sign(*end))
                if (!(end = skip_piece(end))) return "a quote is not closed";
            while (s < end) {
                if (starts_with(s, "\\\n")) s += 2;
                else *out++ = *s++;
            }
        }
        *out++ = '\0';
    }
    tokens[count].type = END;
    return 0;
}

static int is_redirect(token_type_t type) {
    return type >= TO_FILE && type <= FROM_FILE;
}

// Returns 0, or what is wrong
static const char *check_line(void) {
    int has_command = 0;        // Since the last sign that ends one
    int has_words = 0, has_group = 0;
    int need_command = 0;       // After | && and ||
    for (int i = 0; ; i++) {
        token_type_t type = tokens[i].type;
        if (is_redirect(type)) {
            if (tokens[++i].type != WORD) return "there is no file name after < or >";
            has_command = 1;
        } else if (type <= ERRORS_TOO) {
            has_words |= type == WORD;
            has_group += type == GROUP;
            if (has_group > 1 || (has_group && has_words))
                return "( ) must be a whole command. Use quotes if it is text";
            if (type != ERRORS_TOO) has_command = 1;
        } else {
            if (!has_command && (type != END || need_command))
                return "a command is missing";
            if (type == END) return 0;
            need_command = type == PIPE || type == AND || type == OR;
            has_command = has_words = has_group = 0;
        }
    }
}

// ---- Filling in words ----

static char expanded[EXPANDED_MAX];     // The text of all words
static int expanded_size;
static char *words[MAX_WORDS + MAX_STAGES];     // Each command ends with a 0
static int word_count;
static const char *expand_error;

// A * or ? that wasn't in quotes, until it is clear if it matches any files
#define ANY_TEXT '\x01'
#define ANY_CHAR '\x02'

static void add_char(char c) {
    if (expanded_size == EXPANDED_MAX) expand_error = "the words are too long";
    else expanded[expanded_size++] = c;
}

static void add_text(const char *text) {
    while (*text) add_char(*text++);
}

static void add_number(int number) {
    char digits[12];
    int n = 0;
    if (number < 0) add_char('-');
    unsigned int rest = number < 0 ? -(unsigned int)number : (unsigned int)number;
    do {
        digits[n++] = '0' + rest % 10;
        rest /= 10;
    } while (rest);
    while (n > 0) add_char(digits[--n]);
}

// The word starts at `start` in expanded, and ends with what was added last
static void finish_word(int start) {
    add_char('\0');
    if (expand_error) return;
    if (word_count == MAX_WORDS) { expand_error = "there are too many words"; return; }
    words[word_count++] = expanded + start;
}

static int matches(const char *name, const char *pattern) {
    // When something doesn't fit, go back to the last * and let it take one more
    const char *retry_name = 0, *retry_pattern = 0;
    while (*name) {
        if (*pattern == ANY_TEXT) {
            retry_pattern = ++pattern;
            retry_name = name;
        } else if (*pattern == ANY_CHAR || *pattern == *name) {
            pattern++;
            name++;
        } else if (retry_name) {
            name = ++retry_name;
            pattern = retry_pattern;
        } else {
            return 0;
        }
    }
    while (*pattern == ANY_TEXT) pattern++;
    return *pattern == '\0';
}

static int comes_before(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a < (unsigned char)*b;
}

// Replace a word that has a * or ? by the names that match, in alphabetical order.
// Those can only be in the last part of a path. Returns 0 if there are none.
static int add_matches(int start) {
    static char pattern[DIR_PATH_MAX];
    const char *word = expanded + start;
    unsigned long length = expanded_size - start;
    if (length >= sizeof(pattern)) return 0;
    unsigned long name = 0;             // Where the last part starts
    for (unsigned long i = 0; i < length; i++) {
        pattern[i] = word[i];
        if (word[i] == '/') name = i + 1;
    }
    pattern[length] = '\0';
    for (unsigned long i = 0; i < name; i++)
        if (pattern[i] == ANY_TEXT || pattern[i] == ANY_CHAR) return 0;

    char folder[DIR_PATH_MAX];
    copy_text(folder, pattern, name + 1);
    int entry_count = list_folder(name > 0 ? folder : ".");
    expanded_size = start;
    int found = 0;
    while (1) {
        int first = -1;
        for (int i = 0; i < entry_count; i++)
            if (entries[i].name[0] && matches(entries[i].name, pattern + name) &&
                (first < 0 || comes_before(entries[i].name, entries[first].name)))
                first = i;
        if (first < 0) break;
        int next = expanded_size;
        add_text(folder);
        add_text(entries[first].name);
        finish_word(next);
        entries[first].name[0] = '\0';  // Done
        found = 1;
    }
    if (!found) add_text(pattern);      // Put it back
    return found;
}

// Add a word: without its quotes, and with $ * and ? filled in
static void expand(const char *raw) {
    int start = expanded_size;
    int had_quotes = 0, has_pattern = 0;
    char quote = '\0';
    for (; *raw; raw++) {
        if (*raw == '\\' && raw[1] && (!quote || (quote == '"' &&
            (raw[1] == '"' || raw[1] == '\\' || raw[1] == '$')))) {
            add_char(*++raw);           // It has no special meaning then
            had_quotes = 1;
        } else if (quote ? *raw == quote : (*raw == '"' || *raw == '\'')) {
            quote = quote ? '\0' : *raw;
            had_quotes = 1;
        } else if (*raw == '$' && quote != '\'' && raw[1] == '?') {
            add_number(status);
            raw++;
        } else if (*raw == '$' && quote != '\'' && raw[1] == '#') {
            add_number(script_arg_count > 0 ? script_arg_count - 1 : 0);
            raw++;
        } else if (*raw == '$' && quote != '\'' && raw[1] >= '0' && raw[1] <= '9') {
            int number = *++raw - '0';
            if (number < script_arg_count) add_text(script_args[number]);
        } else if (!quote && (*raw == '*' || *raw == '?')) {
            add_char(*raw == '*' ? ANY_TEXT : ANY_CHAR);
            has_pattern = 1;
        } else {
            add_char(*raw);
        }
    }
    if (expanded_size == start && !had_quotes) return;  // Such as $1 without arguments
    if (has_pattern) {
        if (add_matches(start) || expand_error) return;
        for (int i = start; i < expanded_size; i++) {
            if (expanded[i] == ANY_TEXT) expanded[i] = '*';
            if (expanded[i] == ANY_CHAR) expanded[i] = '?';
        }
    }
    finish_word(start);
}

// ---- Programs ----

// Programs in the background that haven't ended yet
static struct {
    int id;                     // 0 = this entry is free
    char name[DIR_NAME_MAX];
} jobs[MAX_JOBS];

static void add_job(int id, const char *name) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (jobs[i].id != 0) continue;
        jobs[i].id = id;
        copy_text(jobs[i].name, name, sizeof(jobs[i].name));
        return;
    }
}

// See which programs in the background have ended, and tell the user. Returns how
// many are left.
static int report_jobs(void) {
    int id;
    process_end_t end;
    while ((id = wait(WAIT_ANY, &end, WAIT_NOTHING)) > 0) {
        for (int i = 0; i < MAX_JOBS; i++) {
            if (jobs[i].id != id) continue;
            char text[END_TEXT_MAX];
            if (interactive) printf("[%s %d] %s\n", jobs[i].name, id, end_text(&end, text));
            jobs[i].id = 0;
        }
    }
    int left = 0;
    for (int i = 0; i < MAX_JOBS; i++) left += jobs[i].id != 0;
    return left;
}

// A command, and the files it is connected to. 0 = none.
typedef struct {
    char **words;               // With a 0 at the end
    int count;
    const char *input, *output, *errors;
    int add_to_output;
    int errors_too;             // Errors go where the output goes
    int fds[3];                 // What it gets as FD_KEYBOARD, FD_OUTPUT and FD_ERRORS
    int id;                     // Of the program, or 0 if it isn't running
    int status;
} stage_t;

// Is it a file that starts with "#!"?
static int is_script(const char *path) {
    char start[2] = { 0, 0 };
    int fd = open(path, OPEN_READ);
    if (fd < 0) return 0;
    read(fd, start, 2);
    close(fd);
    return start[0] == '#' && start[1] == '!';
}

static void explain_failure(const char *name, const char *path, int error) {
    // The name of a command that doesn't exist, and not the path of a file
    if (error == ERR_NOT_FOUND && path && !str_equal(name, path))
        print_error("Unknown: %s  (try 'help')\n", name);
    else
        print_error("Can't run %s: %s\n", name, error_text(error));
}

static void start_program(stage_t *stage, int background) {
    // SPAWN_JOIN: programs that are connected share the keyboard, so Ctrl+C stops all
    int flags = background  ? 0 :
                interactive ? SPAWN_KEYBOARD | SPAWN_JOIN | SPAWN_SURVIVE :
                              SPAWN_KEYBOARD | SPAWN_JOIN;
    char buf[DIR_PATH_MAX];
    const char *path = program_path(stage->words[0], buf);
    int id = ERR_NAME;
    if (path && is_script(path)) {
        char *argv[MAX_WORDS + 2];
        argv[0] = "sh";
        argv[1] = buf;
        for (int i = 1; i <= stage->count; i++) argv[i + 1] = stage->words[i];
        id = spawn_with("/bin/sh", argv, flags, stage->fds);
    } else if (path) {
        id = spawn_with(path, stage->words, flags, stage->fds);
    }
    if (id < 0) {
        explain_failure(stage->words[0], path, id);
        return;
    }
    if (background) {
        add_job(id, stage->words[0]);
        if (interactive) printf("Started %s as task %d\n", stage->words[0], id);
        stage->status = 0;
    } else {
        stage->id = id;
    }
}

// Wait for a program in the foreground. Returns 1 if the user stopped it.
static int finish_program(stage_t *stage) {
    process_end_t end;
    wait(stage->id, &end, 0);
    stage->status = end.reason == END_EXIT ? end.code : 1;
    // A program that was stopped can leave the terminal in a strange state: a second screen,
    // no cursor, other colors, a part that scrolls
    if (interactive && end.reason != END_EXIT)
        printf("\0337\033[r\0338\033[?25h\033[?1l\033>\033[?1000;1002;1004;1006;2004;1049l\033[m");
    if (end.reason == END_CTRL_C) return 1;
    // The kernel has already described a fault. With exit code 1, the program
    // itself has said what went wrong. 141 is from the C library, and normal: nobody reads
    // the pipe any more, as in "tree / | head 3".
    if (end.reason == END_KILLED ||
        (interactive && end.reason == END_EXIT && end.code != 0 && end.code != 1 &&
         end.code != 141)) {
        char text[END_TEXT_MAX];
        print_error("[%s %d] %s\n", stage->words[0], stage->id, end_text(&end, text));
    }
    return 0;
}

// ---- Commands of the shell itself ----

static const char help[] =
    "Files and folders:\n"
    "  ls [FOLDER]     List what is in a folder\n"
    "  cd [FOLDER]     Go to a folder (cd .. to go up)\n"
    "  pwd             Show which folder you are in\n"
    "  cat, more FILE  Show a file, at once or one screen at a time\n"
    "  vim FILE        Edit a file. To leave: Esc, then :wq to save, or :q! not to\n"
    "  write FILE      Replace a file with what you type\n"
    "  note FILE       Add what you type to the end of a file\n"
    "  copy FROM TO    Copy a file\n"
    "  touch FILES     Create empty files\n"
    "  rm PATHS        Delete files and empty folders\n"
    "  mkdir, rmdir    Create or delete folders\n"
    "  disk            Show how much room there is on the SD card, the folder /sd.\n"
    "                  Only what is in there is still there after a reboot\n"
    "\nWith a file, or after | :\n"
    "  grep TEXT       Show only the lines that contain a text\n"
    "  head N          Show only the first N lines\n"
    "  sort            Put the lines in alphabetical order\n"
    "  wc              Count lines, words and bytes\n"
    "\nSystem:\n"
    "  info, time      Describe the system, or how long it has been on\n"
    "  mem, cpus       Show memory, or what each core does\n"
    "  ps, top         List all tasks, once or live\n"
    "  kill IDS        End tasks\n"
    "\nNetwork:\n"
    "  net             Show the address and the state of the network\n"
    "  ping HOST       See if another computer answers\n"
    "  get URL [FILE]  Download a page or a file (only http://)\n"
    "\nTry these:\n"
    "  burn, sleep MS, hello, keys, echo, spin, repeat, together, private, fault, snoop,\n"
    "  heaptest, floattest, calc '2 * sin(0.5)'\n"
    "\nCombining commands:\n"
    "  A | B           B reads what A prints\n"
    "  A > FILE        Print to a file. >> adds to the end, 2> is for errors,\n"
    "                  and 2>&1 sends errors where the output goes\n"
    "  A < FILE        Read a file instead of the keyboard\n"
    "  A &             Don't wait for it. The command wait does that later\n"
    "  A ; B           One after the other. && only if A went well, || only if not\n"
    "  *.txt  a?       All names that match\n"
    "  (A ; B) > FILE  Several commands as if they were one\n"
    "  'a b' \"a b\"     One word. In \"\", $? is still filled in. \\ is for one character\n"
    "  $?              How the last command ended, 0 is good\n"
    "\nScripts are files with commands. Start one with sh FILE ARGUMENTS, or by its name\n"
    "if the first line is #!/bin/sh. $1 to $9 are the arguments, $# is how many.\n"
    "\nThe shell:\n"
    "  run             List all programs, which are the files in /bin\n"
    "  history, clear  Show the last commands, or clear the screen\n"
    "  sh, exit        Start another shell in this one, or leave it. From the first\n"
    "                  one, you get to the kernel's own console, to test its parts\n"
    "  Up/Down, Tab    Go through the history, or complete a command or file name\n"
    "  Ctrl+C          Cancel the line, or stop the programs that run\n"
    "  Ctrl+\\          Stop them even if they ignore Ctrl+C\n"
    "  Ctrl+U, Ctrl+L  Clear the line or the screen\n";

static int kill_tasks(char *const ids[]) {
    if (!ids[0]) {
        print_error("Usage: kill IDS (see ps)\n");
        return 1;
    }
    int result = 0;
    for (; *ids; ids++) {
        int id = parse_number(*ids);
        if (id == getpid()) {
            print_error("kill: %d is this shell (use exit)\n", id);
            result = 1;
            continue;
        }
        // 0 is the kernel's own task, and also what isn't a number
        int error = id == 0 && !str_equal(*ids, "0") ? ERR_NO_TASK : kill(id);
        if (error < 0) {
            print_error("kill: can't end task %s: %s\n", *ids, error_text(error));
            result = 1;
        }
    }
    return result;
}

static int wait_for_jobs(void) {
    // Not with wait(), because we couldn't notice Ctrl+C then
    while (report_jobs() > 0) {
        if (interactive && try_key() == KEY_CTRL_C) {
            printf("^C\n");
            return 1;
        }
        sleep_ms(50);
    }
    return 0;
}

static int run_builtin(int count, char *args[]) {
    const char *name = args[0];
    // Most of these can't be programs, because they are about this process itself.
    // ps and kill could, but they have to work when there are too many tasks.
    if (str_equal(name, "exit")) exit(count > 1 ? parse_number(args[1]) : interactive ? 0 : status);
    if (str_equal(name, "kill")) return kill_tasks(args + 1);
    if (str_equal(name, "wait")) return wait_for_jobs();
    if (str_equal(name, "ps")) return print_tasks() < 0;
    if (str_equal(name, "history")) {
        show_history();
    } else if (str_equal(name, "help")) {
        print_text(help, sizeof(help) - 1);
    } else if (str_equal(name, "clear")) {
        printf("\033[2J\033[H");
    } else if (str_equal(name, "pwd")) {
        char path[DIR_PATH_MAX];
        int length = get_dir(path, sizeof(path));
        if (length < 0) {
            print_error("pwd: %s\n", error_text(length));
            return 1;
        }
        printf("%s\n", path);
    } else if (str_equal(name, "cd")) {
        const char *folder = count > 1 ? args[1] : "/";
        int error = change_dir(folder);
        if (error) {
            print_error("cd: can't go to %s: %s\n", folder, error_text(error));
            return 1;
        }
    }
    return 0;
}

// ---- Running a line ----

static stage_t stages[MAX_STAGES];

// Read the commands from token t up to the sign that ends them, and leave t there.
// Returns how many there are, or -1 if something is too big.
static int parse_pipeline(int *t) {
    int count = 0;
    expanded_size = 0;
    word_count = 0;
    expand_error = 0;
    while (1) {
        if (count == MAX_STAGES) {
            print_error("sh: there are too many commands after each other\n");
            return -1;
        }
        stage_t *stage = &stages[count++];
        int first = word_count;
        stage->input = stage->output = stage->errors = 0;
        stage->add_to_output = stage->errors_too = 0;
        for (; tokens[*t].type < PIPE || is_redirect(tokens[*t].type); (*t)++) {
            token_type_t type = tokens[*t].type;
            if (type == WORD) {
                expand(tokens[*t].text);
                continue;
            }
            if (type == ERRORS_TOO) {
                stage->errors_too = 1;
                continue;
            }
            if (type == GROUP) {
                // Another shell runs these, with the same $1 and so on
                const char *args[] = { "/bin/sh", "-c", tokens[*t].text };
                for (int i = 0; i < 2 + (script_arg_count ? script_arg_count : 1); i++) {
                    int start = expanded_size;
                    add_text(i < 3 ? args[i] : script_args[i - 2]);
                    finish_word(start);
                }
                continue;
            }
            // The name goes in the list for a moment, to see that it is one word
            int name = word_count;
            expand(tokens[++*t].text);
            if (!expand_error && word_count != name + 1)
                expand_error = "the name after < or > must be one word";
            if (expand_error) break;
            word_count = name;
            if (type == FROM_FILE)           stage->input = words[name];
            else if (type == ERRORS_TO_FILE) stage->errors = words[name];
            else                             stage->output = words[name];
            if (type == TO_FILE)     stage->add_to_output = 0;
            if (type == ADD_TO_FILE) stage->add_to_output = 1;
        }
        if (expand_error || word_count + 1 >= MAX_WORDS + MAX_STAGES) {
            print_error("sh: %s\n", expand_error ? expand_error : "there are too many words");
            return -1;
        }
        stage->words = &words[first];
        stage->count = word_count - first;
        words[word_count++] = 0;

        // "run NAME" is the same as NAME, and used to be the only way
        if (stage->count > 0 && str_equal(stage->words[0], "run")) {
            static char *list[] = { "ls", "/bin", 0 };
            if (stage->count > 1) {
                stage->words++;
                stage->count--;
            } else {
                stage->words = list;
                stage->count = 2;
            }
        }
        if (tokens[*t].type != PIPE) return count;
        (*t)++;
    }
}

static void close_file(int fd) {
    if (fd >= FD_FILES) close(fd);
}

// A command's output, and its errors, which can go to the same file
static void close_output(const stage_t *stage) {
    close_file(stage->fds[1]);
    if (stage->fds[2] != stage->fds[1]) close_file(stage->fds[2]);
}

// Open a file for one of a command's fds, instead of what it had. Returns 0, or -1.
static int redirect(int *fd, const char *path, int flags) {
    if (!path) return 0;
    int file = open(path, flags);
    if (file < 0) {
        print_error("sh: can't open %s: %s\n", path, error_text(file));
        return -1;
    }
    close_file(*fd);
    *fd = file;
    return 0;
}

// Returns 1 if the user stopped it with Ctrl+C
static int run_pipeline(int count, int background) {
    int input = FD_KEYBOARD;            // For the next command
    int started = 0;
    for (; started < count; started++) {
        stage_t *stage = &stages[started];
        int ends[2] = { FD_KEYBOARD, FD_OUTPUT };
        int error = started < count - 1 ? make_pipe(ends) : 0;
        if (error) {
            print_error("sh: can't create a pipe: %s\n", error_text(error));
            break;
        }
        stage->fds[0] = input;
        stage->fds[1] = ends[1];
        stage->fds[2] = FD_ERRORS;
        input = ends[0];
        stage->id = 0;
        stage->status = 1;

        int to_file = OPEN_WRITE | OPEN_CREATE;
        if (redirect(&stage->fds[0], stage->input, OPEN_READ) == 0 &&
            redirect(&stage->fds[1], stage->output,
                     to_file | (stage->add_to_output ? OPEN_APPEND : OPEN_TRUNCATE)) == 0 &&
            redirect(&stage->fds[2], stage->errors, to_file | OPEN_TRUNCATE) == 0) {
            if (stage->errors_too && !stage->errors) stage->fds[2] = stage->fds[1];
            if (stage->count == 0) stage->status = 0;           // Only "> FILE"
            else if (is_builtin(stage->words[0])) {
                close_file(stage->fds[0]);      // None of them reads anything
                continue;                       // They run below
            } else start_program(stage, background);
        }
        // The programs have these now. If we kept them, nobody would see the end of
        // a pipe.
        close_file(stage->fds[0]);
        close_output(stage);
        stage->count = 0;
    }
    close_file(input);

    // Our own commands come last, so that whoever reads from them is there already
    for (int i = 0; i < started; i++) {
        stage_t *stage = &stages[i];
        if (stage->count == 0) continue;
        output_fd = stage->fds[1];
        error_fd = stage->fds[2];
        stage->status = run_builtin(stage->count, stage->words);
        output_fd = FD_OUTPUT;
        error_fd = FD_ERRORS;
        close_output(stage);
    }

    int stopped = 0;
    for (int i = 0; i < started; i++)
        if (stages[i].id != 0) stopped |= finish_program(&stages[i]);
    status = started < count ? 1 : stages[count - 1].status;
    if (stopped) printf("^C\n");
    return stopped;
}

static void run_line(const char *text) {
    const char *problem = split_line(text);
    if (!problem) problem = check_line();
    if (problem) {
        print_error("sh: %s\n", problem);
        status = 1;
        return;
    }

    token_type_t before = NEXT;         // The sign before this command
    for (int t = 0; tokens[t].type != END; t++) {
        int skip = (before == AND && status != 0) || (before == OR && status == 0);
        int count = 0;
        if (skip)
            while (tokens[t].type <= FROM_FILE) t++;
        else
            count = parse_pipeline(&t);
        if (count < 0) {
            status = 1;
            return;
        }
        before = tokens[t].type;
        if (count > 0 && run_pipeline(count, before == BACKGROUND)) return;
        if (before == END) return;
    }
}

static int run_script(int fd) {
    static reader_t script;
    static char text[SCRIPT_MAX];
    script.fd = fd;
    while (1) {
        int length = read_line(&script, text, SCRIPT_MAX);
        if (length < 0) return status;
        if (length == SCRIPT_MAX - 1) {
            print_error("sh: a line in the script is too long\n");
            return 1;
        }
        run_line(text);
        report_jobs();          // The kernel only keeps a few
    }
}

int main(int argc, char *argv[]) {
    if (argc > 1) {
        int is_text = str_equal(argv[1], "-c") && argc > 2;
        script_args = argv + (is_text ? 2 : 1);
        script_arg_count = argc - (is_text ? 2 : 1);
        if (is_text) {
            run_line(argv[2]);
            return status;
        }
        int fd = open(argv[1], OPEN_READ);
        if (fd < 0) {
            print_error("sh: can't open %s: %s\n", argv[1], error_text(fd));
            return 1;
        }
        return run_script(fd);
    }
    // Without a prompt if the user couldn't see it, as in "sh | cat"
    if (fd_kind(FD_KEYBOARD) != KIND_SERIAL || fd_kind(FD_OUTPUT) != KIND_SERIAL)
        return run_script(FD_KEYBOARD);

    interactive = 1;
    catch_ctrl_c(1);
    printf("Type 'help' for commands. Tab completes them, and Up/Down shows earlier ones.\n\n");
    while (1) {
        report_jobs();
        print_prompt();
        read_command();
        history_add(line.text);
        run_line(line.text);
    }
}
