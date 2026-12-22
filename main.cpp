/*
 * ============================================================================
 *  LINUX SYSTEM ADMINISTRATION AND PROCESS MANAGEMENT TOOLKIT
 *  Course  : Operating Systems - Major Project
 *  Build   : g++ -Wall -o toolkit main.cpp   (or simply: make)
 *  Run     : ./toolkit
 *
 *  Modules
 *    1. System Information and Monitoring
 *    2. Process Monitoring and Management
 *    3. File and Directory Management
 *    4. Process Creation using fork()
 *    5. Process Execution using exec()
 *    6. Process Termination and Synchronization
 *    7. File Permissions Management
 *    8. Advanced Features (challenges + Integration Challenge)
 *
 *  Notes
 *    - fork(), exec*(), wait(), waitpid(), exit() are called DIRECTLY
 *      (never through system() or a shell).
 *    - All file operations are restricted to the working directory
 *      (absolute paths and ".." are rejected).
 *    - Every operation is written to toolkit.log with date and time.
 * ============================================================================
 */

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace std;

static const string LOG_FILE = "toolkit.log";
static const string BACKUP_DIR = "backup";
static const string HELPER_PROGRAM = "./student_helper";

/* ========================================================================== */
/*  GENERAL UTILITIES                                                         */
/* ========================================================================== */

/* Current date/time as a printable string. */
static string nowString() {
    time_t t = time(nullptr);
    char buf[64];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", localtime(&t));
    return buf;
}

/* Advanced Feature 4 (Execution Log): append one line per operation. */
static void logOp(const string &msg) {
    ofstream f(LOG_FILE, ios::app);
    if (f) f << "[" << nowString() << "] " << msg << "\n";
}

static string trim(const string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

/* Read one line safely. Exits cleanly if stdin is closed (Ctrl+D). */
static string readLine(const string &prompt) {
    cout << prompt << flush;
    string s;
    if (!getline(cin, s)) {
        cout << "\nInput closed. Exiting.\n";
        logOp("Input closed - application exited");
        exit(0);
    }
    return trim(s);
}

/* Read an integer in [lo, hi]; keeps asking until the input is valid.
 * Handles empty and non-numeric input. */
static int readInt(const string &prompt, long lo, long hi) {
    while (true) {
        string s = readLine(prompt);
        if (!s.empty()) {
            char *end = nullptr;
            errno = 0;
            long v = strtol(s.c_str(), &end, 10);
            if (*end == '\0' && errno == 0 && v >= lo && v <= hi) return (int)v;
        }
        cout << "Invalid input. Please enter a number between " << lo << " and "
             << hi << ".\n";
    }
}

/* Keep every file operation inside the working directory. */
static bool safePath(const string &p, string &err) {
    if (p.empty()) { err = "Name cannot be empty."; return false; }
    if (p[0] == '/') {
        err = "Absolute paths are not allowed (restricted to working directory).";
        return false;
    }
    stringstream ss(p);
    string part;
    while (getline(ss, part, '/'))
        if (part == "..") {
            err = "'..' is not allowed (restricted to working directory).";
            return false;
        }
    return true;
}

/* Prompt for a path and validate it. Returns false (with message) if invalid. */
static bool askPath(const string &prompt, string &out) {
    out = readLine(prompt);
    string err;
    if (!safePath(out, err)) {
        cout << "Error: " << err << "\n";
        return false;
    }
    return true;
}

static bool pathExists(const string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

/* Run a command with popen() and return its trimmed output.
 * Only used for Modules 1-3 style information gathering (allowed). */
static string runCmd(const char *cmd) {
    string out;
    FILE *p = popen(cmd, "r");
    if (!p) return "(unavailable)";
    char buf[512];
    while (fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    out = trim(out);
    return out.empty() ? "(unavailable)" : out;
}

/* "rwxr-xr-x" style string from a mode. */
static string modeStr(mode_t m) {
    string s = "---------";
    const char *r = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        if (m & (1 << (8 - i))) s[i] = r[i];
    return s;
}

/* "644" style string from a mode. */
static string octalStr(mode_t m) {
    char b[16];
    snprintf(b, sizeof b, "%03o", (unsigned)(m & 07777));
    return b;
}

/* Describe how a child ended, given the status from wait()/waitpid(). */
static void describeStatus(int status) {
    if (WIFEXITED(status))
        cout << "Child Exit Status: " << WEXITSTATUS(status) << "\n";
    else if (WIFSIGNALED(status))
        cout << "Child was killed by signal " << WTERMSIG(status) << " ("
             << strsignal(WTERMSIG(status)) << ")\n";
    else
        cout << "Child ended in an unknown way (raw status " << status << ")\n";
}

/* Copy src -> dst using read()/write(). Fails if dst already exists. */
static bool copyFile(const string &src, const string &dst, string &err) {
    int in = open(src.c_str(), O_RDONLY);
    if (in < 0) { err = "Cannot open source: " + string(strerror(errno)); return false; }
    int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (out < 0) {
        err = "Cannot create destination: " + string(strerror(errno));
        close(in);
        return false;
    }
    char buf[4096];
    ssize_t n;
    bool ok = true;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) { err = strerror(errno); ok = false; break; }
            off += w;
        }
        if (!ok) break;
    }
    if (n < 0) { err = strerror(errno); ok = false; }
    close(in);
    close(out);
    return ok;
}

/* fork() wrapper: flush all buffered output first. Without this, text still
 * sitting in the stdio/iostream buffer (e.g. when output is piped or redirected
 * to a file) would be copied into the child and printed twice. */
static pid_t safeFork() {
    cout.flush();
    fflush(nullptr);
    return fork();
}

/* Make backup/<basename> (adds a time suffix if the name is taken). */
static bool backupFile(const string &src, string &destOut, string &err) {
    struct stat st;
    if (stat(src.c_str(), &st) != 0) { err = strerror(errno); return false; }
    if (!S_ISREG(st.st_mode)) { err = "Not a regular file."; return false; }
    if (mkdir(BACKUP_DIR.c_str(), 0755) != 0 && errno != EEXIST) {
        err = "Cannot create backup directory: " + string(strerror(errno));
        return false;
    }
    size_t slash = src.find_last_of('/');
    string base = (slash == string::npos) ? src : src.substr(slash + 1);
    string dest = BACKUP_DIR + "/" + base;
    if (pathExists(dest)) {
        char suffix[32];
        time_t t = time(nullptr);
        strftime(suffix, sizeof suffix, ".%Y%m%d_%H%M%S", localtime(&t));
        dest += suffix;
    }
    destOut = dest;
    return copyFile(src, dest, err);
}

/* ========================================================================== */
/*  /proc HELPERS (used by Module 2, 6 and advanced features)                 */
/* ========================================================================== */

struct ProcInfo {
    pid_t pid;
    string name;
    char state;
};

static bool allDigits(const char *s) {
    if (!*s) return false;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s)) return false;
    return true;
}

/* Read name and state of one process from /proc/<pid>/stat. */
static bool readProc(pid_t pid, ProcInfo &pi) {
    ifstream f("/proc/" + to_string(pid) + "/stat");
    string line;
    if (!f || !getline(f, line)) return false;
    size_t a = line.find('('), b = line.rfind(')');
    if (a == string::npos || b == string::npos || b + 2 >= line.size()) return false;
    pi.pid = pid;
    pi.name = line.substr(a + 1, b - a - 1);
    pi.state = line[b + 2];
    return true;
}

static string lower(string s) {
    transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return tolower(c); });
    return s;
}

/* Find every process whose name contains `pattern`. */
static vector<ProcInfo> findProcs(const string &pattern) {
    vector<ProcInfo> res;
    DIR *d = opendir("/proc");
    if (!d) return res;
    struct dirent *e;
    string pat = lower(pattern);
    while ((e = readdir(d)) != nullptr) {
        if (!allDigits(e->d_name)) continue;
        ProcInfo pi;
        if (!readProc((pid_t)atoi(e->d_name), pi)) continue;
        if (lower(pi.name).find(pat) != string::npos) res.push_back(pi);
    }
    closedir(d);
    sort(res.begin(), res.end(),
         [](const ProcInfo &x, const ProcInfo &y) { return x.pid < y.pid; });
    return res;
}

static string stateName(char s) {
    switch (s) {
        case 'R': return "Running";
        case 'S': return "Sleeping";
        case 'D': return "Disk sleep";
        case 'Z': return "Zombie";
        case 'T': return "Stopped";
        case 't': return "Tracing stop";
        case 'I': return "Idle";
        default:  return "Unknown";
    }
}

/* ========================================================================== */
/*  MODULE 1: SYSTEM INFORMATION AND MONITORING                               */
/* ========================================================================== */

static void showSystemInfo() {
    cout << "\n-------- SYSTEM INFORMATION --------\n";
    cout << "Username: " << runCmd("whoami") << "\n";
    cout << "Operating System: " << runCmd("uname -sr") << "\n";
    cout << "Current Date/Time: " << runCmd("date") << "\n";
    cout << "CPU Information: "
         << runCmd("lscpu | grep -m1 'Model name' | sed 's/.*: *//'") << "\n";
    cout << "Memory Usage: "
         << runCmd("free -h | awk '/Mem:/ {print $3 \" used of \" $2}'") << "\n";
    cout << "Disk Usage: "
         << runCmd("df -h . | awk 'NR==2 {print $5 \" used (\" $3 \" of \" $2 \")\"}'")
         << "\n";
    cout << "System Uptime: " << runCmd("uptime -p") << "\n";
    cout << "System information displayed successfully!\n";
    logOp("Module 1: displayed system information");
}

/* ========================================================================== */
/*  MODULE 2: PROCESS MONITORING AND MANAGEMENT                               */
/* ========================================================================== */

static void displayProcesses() {
    cout << "\nTop running processes (by memory):\n";
    string out = runCmd("ps -eo pid,ppid,stat,%cpu,%mem,comm --sort=-%mem | head -n 15");
    if (out != "(unavailable)") {
        cout << out << "\n";
    } else {
        /* Fallback if ps is missing: read /proc directly. */
        vector<ProcInfo> v = findProcs("");
        cout << "PID\tSTATE\tNAME\n";
        for (size_t i = 0; i < v.size() && i < 15; i++)
            cout << v[i].pid << "\t" << v[i].state << "\t" << v[i].name << "\n";
    }
    logOp("Module 2: displayed running processes");
}

static void searchProcess() {
    string name = readLine("Enter process name: ");
    if (name.empty()) { cout << "Error: process name cannot be empty.\n"; return; }
    vector<ProcInfo> v = findProcs(name);
    if (v.empty()) {
        cout << "Process not found: " << name << "\n";
    } else {
        cout << "Process Found!\n";
        for (size_t i = 0; i < v.size(); i++)
            cout << "Process ID: " << v[i].pid << "  (" << v[i].name << ")\n";
    }
    logOp("Module 2: searched process '" + name + "' -> " + to_string(v.size()) + " match(es)");
}

static void terminateProcess() {
    int pid = readInt("Enter PID to terminate: ", 1, 4194304);
    if (pid <= 1 || pid == getpid() || pid == getppid()) {
        cout << "Refused: PID " << pid << " is protected (init, this toolkit, or its parent shell).\n";
        logOp("Module 2: refused to terminate protected PID " + to_string(pid));
        return;
    }
    cout << "1. SIGTERM (polite request)\n2. SIGKILL (force)\n";
    int sig = (readInt("Select signal: ", 1, 2) == 1) ? SIGTERM : SIGKILL;
    if (kill((pid_t)pid, sig) == 0) {
        usleep(300000);
        if (kill((pid_t)pid, 0) != 0 && errno == ESRCH)
            cout << "Process " << pid << " terminated successfully!\n";
        else
            cout << "Signal sent to process " << pid << ", but it is still running (it may be handling the signal or exiting).\n";
        logOp("Module 2: sent signal " + to_string(sig) + " to PID " + to_string(pid));
    } else if (errno == ESRCH) {
        cout << "Error: process " << pid << " does not exist.\n";
        logOp("Module 2: terminate failed - PID " + to_string(pid) + " does not exist");
    } else if (errno == EPERM) {
        cout << "Error: permission denied - cannot terminate process " << pid << ".\n";
        logOp("Module 2: terminate failed - permission denied for PID " + to_string(pid));
    } else {
        cout << "Error: could not terminate process: " << strerror(errno) << "\n";
    }
}

static void processMonitoring() {
    cout << "\n-------- PROCESS MONITORING --------\n"
            "1. Display Running Processes\n"
            "2. Search for a Process\n"
            "3. Terminate a Process\n"
            "4. Back\n";
    switch (readInt("Enter choice: ", 1, 4)) {
        case 1: displayProcesses(); break;
        case 2: searchProcess(); break;
        case 3: terminateProcess(); break;
        default: break;
    }
}

/* ========================================================================== */
/*  MODULE 3: FILE AND DIRECTORY MANAGEMENT                                   */
/* ========================================================================== */

static void createFile() {
    string name;
    if (!askPath("Enter file name: ", name)) return;
    /* O_EXCL makes open() fail if the file already exists (duplicate check). */
    int fd = open(name.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        if (errno == EEXIST) cout << "Error: '" << name << "' already exists.\n";
        else cout << "Error: cannot create file: " << strerror(errno) << "\n";
        logOp("Module 3: create file '" + name + "' FAILED: " + strerror(errno));
        return;
    }
    close(fd);
    cout << "File created successfully!\n";
    logOp("Module 3: created file '" + name + "'");
}

static void createDirectory() {
    string name;
    if (!askPath("Enter directory name: ", name)) return;
    if (mkdir(name.c_str(), 0755) != 0) {
        if (errno == EEXIST) cout << "Error: '" << name << "' already exists.\n";
        else cout << "Error: cannot create directory: " << strerror(errno) << "\n";
        logOp("Module 3: mkdir '" + name + "' FAILED: " + strerror(errno));
        return;
    }
    cout << "Directory created successfully!\n";
    logOp("Module 3: created directory '" + name + "'");
}

static void copyFileMenu() {
    string src, dst;
    if (!askPath("Enter source file: ", src)) return;
    if (!askPath("Enter destination file: ", dst)) return;
    struct stat st;
    if (stat(src.c_str(), &st) != 0) {
        cout << "Error: source file not found: " << strerror(errno) << "\n";
        logOp("Module 3: copy FAILED - source '" + src + "' missing");
        return;
    }
    if (!S_ISREG(st.st_mode)) { cout << "Error: source is not a regular file.\n"; return; }
    string err;
    if (copyFile(src, dst, err)) {
        cout << "File copied successfully!\n";
        logOp("Module 3: copied '" + src + "' -> '" + dst + "'");
    } else {
        cout << "Error: " << err << "\n";
        logOp("Module 3: copy '" + src + "' -> '" + dst + "' FAILED: " + err);
    }
}

static void renameFileMenu() {
    string src, dst;
    if (!askPath("Enter current name: ", src)) return;
    if (!askPath("Enter new name/location: ", dst)) return;
    if (!pathExists(src)) { cout << "Error: '" << src << "' does not exist.\n"; return; }
    if (pathExists(dst)) { cout << "Error: '" << dst << "' already exists.\n"; return; }
    if (rename(src.c_str(), dst.c_str()) == 0) {
        cout << "File renamed/moved successfully!\n";
        logOp("Module 3: renamed '" + src + "' -> '" + dst + "'");
    } else {
        cout << "Error: " << strerror(errno) << "\n";
        logOp("Module 3: rename FAILED: " + string(strerror(errno)));
    }
}

static void deleteFileMenu() {
    string name;
    if (!askPath("Enter file/empty directory to delete: ", name)) return;
    struct stat st;
    if (stat(name.c_str(), &st) != 0) {
        cout << "Error: '" << name << "' not found.\n";
        logOp("Module 3: delete FAILED - '" + name + "' not found");
        return;
    }
    string ans = lower(readLine("Really delete '" + name + "'? (y/n): "));
    if (ans != "y" && ans != "yes") { cout << "Cancelled.\n"; return; }
    int r = S_ISDIR(st.st_mode) ? rmdir(name.c_str()) : unlink(name.c_str());
    if (r == 0) {
        cout << "Deleted successfully!\n";
        logOp("Module 3: deleted '" + name + "'");
    } else {
        cout << "Error: " << strerror(errno) << "\n";
        logOp("Module 3: delete '" + name + "' FAILED: " + strerror(errno));
    }
}

static void listFiles() {
    string dir = readLine("Enter directory (blank = current): ");
    if (dir.empty()) dir = ".";
    string err;
    if (!safePath(dir, err)) { cout << "Error: " << err << "\n"; return; }
    DIR *d = opendir(dir.c_str());
    if (!d) {
        cout << "Error: cannot open directory: " << strerror(errno) << "\n";
        logOp("Module 3: list '" + dir + "' FAILED: " + strerror(errno));
        return;
    }
    vector<string> names;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) names.push_back(e->d_name);
    closedir(d);
    sort(names.begin(), names.end());
    cout << "Contents of '" << dir << "':\n";
    for (size_t i = 0; i < names.size(); i++) {
        struct stat st;
        string full = dir + "/" + names[i];
        if (stat(full.c_str(), &st) != 0) continue;
        printf("  %c%s %8lld  %s\n", S_ISDIR(st.st_mode) ? 'd' : '-',
               modeStr(st.st_mode).c_str(), (long long)st.st_size, names[i].c_str());
    }
    logOp("Module 3: listed directory '" + dir + "'");
}

static void fileInfo() {
    string name;
    if (!askPath("Enter file name: ", name)) return;
    struct stat st;
    if (stat(name.c_str(), &st) != 0) {
        cout << "Error: " << strerror(errno) << "\n";
        logOp("Module 3: stat '" + name + "' FAILED: " + strerror(errno));
        return;
    }
    char mt[64];
    strftime(mt, sizeof mt, "%Y-%m-%d %H:%M:%S", localtime(&st.st_mtime));
    cout << "File: " << name << "\n"
         << "Type: " << (S_ISDIR(st.st_mode) ? "directory" : S_ISREG(st.st_mode) ? "regular file" : "other") << "\n"
         << "Size: " << (long long)st.st_size << " bytes\n"
         << "Permissions: " << octalStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n"
         << "Owner UID: " << st.st_uid << "  Group GID: " << st.st_gid << "\n"
         << "Inode: " << (unsigned long long)st.st_ino << "  Links: " << (unsigned long)st.st_nlink << "\n"
         << "Last modified: " << mt << "\n";
    logOp("Module 3: displayed info for '" + name + "'");
}

static void fileManagement() {
    cout << "\n-------- FILE MANAGEMENT --------\n"
            "1. Create File\n"
            "2. Create Directory\n"
            "3. Copy File\n"
            "4. Rename File\n"
            "5. Delete File\n"
            "6. List Files\n"
            "7. File Information\n"
            "8. Back\n";
    switch (readInt("Enter choice: ", 1, 8)) {
        case 1: createFile(); break;
        case 2: createDirectory(); break;
        case 3: copyFileMenu(); break;
        case 4: renameFileMenu(); break;
        case 5: deleteFileMenu(); break;
        case 6: listFiles(); break;
        case 7: fileInfo(); break;
        default: break;
    }
}

/* ========================================================================== */
/*  MODULE 4: PROCESS CREATION USING fork()                                   */
/* ========================================================================== */

static void processCreation() {
    cout << "\n-------- PROCESS CREATION --------\n"
         << "Creating child processes...\n";
    cout << "Parent PID: " << getpid() << endl;   /* endl flushes before fork() */

    pid_t kids[2] = {-1, -1};
    for (int i = 0; i < 2; i++) {
        pid_t pid = safeFork();
        if (pid < 0) {
            cout << "Error: fork() failed for child " << (i + 1) << ": " << strerror(errno) << endl;
            continue;
        }
        if (pid == 0) {
            /* ---- CHILD: each child performs a DIFFERENT task ---- */
            cout << "Child " << (i + 1) << " PID: " << getpid()
                 << " (parent: " << getppid() << ")" << endl;
            if (i == 0) {
                long long sum = 0;
                for (int k = 1; k <= 1000000; k++) sum += k;
                cout << "Child 1: Sum of 1..1000000 = " << sum << endl;
            } else {
                string s = "Operating Systems";
                reverse(s.begin(), s.end());
                cout << "Child 2: Reversed string = \"" << s << "\"" << endl;
            }
            usleep(200000);
            cout << "Child " << (i + 1) << ": Task completed." << endl;
            exit(0);
        }
        kids[i] = pid;
    }

    /* ---- PARENT: does its own, different task (counts files in cwd) ---- */
    int count = 0;
    DIR *d = opendir(".");
    if (d) {
        while (readdir(d)) count++;
        closedir(d);
    }
    cout << "Parent: counted " << count << " entries in the working directory." << endl;

    int done = 0;
    for (int i = 0; i < 2; i++) {
        if (kids[i] < 0) continue;
        int status;
        if (waitpid(kids[i], &status, 0) > 0) done++;
    }
    if (done == 2) cout << "Parent: Both child processes completed." << endl;
    else cout << "Parent: only " << done << " child process(es) completed." << endl;
    logOp("Module 4: created 2 children with fork(), " + to_string(done) + " completed");
}

/* ========================================================================== */
/*  MODULE 5: PROCESS EXECUTION USING exec()                                  */
/* ========================================================================== */

static void processExecution() {
    cout << "\n-------- PROCESS EXECUTION --------\n"
            "1. execlp(): run 'echo'\n"
            "2. execv(): run 'ls -l'\n"
            "3. Demonstrate exec() failure handling\n"
            "4. Back\n";
    int c = readInt("Enter choice: ", 1, 4);
    if (c == 4) return;

    cout << "Before exec() call\n";
    cout << "Executing another program...\n" << flush;

    pid_t pid = safeFork();    /* exec in a CHILD so the toolkit itself survives */
    if (pid < 0) { cout << "Error: fork() failed: " << strerror(errno) << "\n"; return; }

    if (pid == 0) {
        if (c == 1) {
            execlp("echo", "echo", "Hello from the executed program!", (char *)nullptr);
        } else if (c == 2) {
            char *args[] = {(char *)"ls", (char *)"-l", (char *)".", nullptr};
            execv("/bin/ls", args);
        } else {
            execl("/nonexistent/program", "program", (char *)nullptr);
        }
        /* If exec() is SUCCESSFUL the process image is replaced, so this code
         * can never run. We only reach here when exec() FAILED. */
        cout << "exec() failed: " << strerror(errno) << endl;
        _exit(127);
    }

    int status;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        cout << "Execution completed.\n";
        cout << "\nWhy don't statements after exec() run?\n"
                "  A successful exec() REPLACES the calling process's code, data, heap and\n"
                "  stack with the new program. The old program no longer exists in that\n"
                "  process, so the lines written after exec() are gone. exec() only returns\n"
                "  (with -1) when it fails, which is why error handling sits right after it.\n";
    } else {
        cout << "Execution failed (child exit code " << (WIFEXITED(status) ? WEXITSTATUS(status) : -1)
             << "). Failure handled correctly - the toolkit keeps running.\n";
    }
    logOp("Module 5: exec demonstration option " + to_string(c) + ", child status " + to_string(status));
}

/* ========================================================================== */
/*  MODULE 6: PROCESS TERMINATION AND SYNCHRONIZATION                         */
/* ========================================================================== */

static void syncWithWait() {
    cout << "\n-------- PROCESS SYNCHRONIZATION (wait + exit(0)) --------\n";
    pid_t pid = safeFork();
    if (pid < 0) { cout << "Error: fork() failed: " << strerror(errno) << "\n"; return; }
    if (pid == 0) {
        cout << "Child: Performing task..." << endl;
        sleep(1);
        cout << "Child: Task completed." << endl;
        cout << "Child: Terminating." << endl;
        exit(0);                      /* normal, successful termination */
    }
    cout << "Parent: Waiting for child..." << endl;
    int status;
    pid_t r = wait(&status);          /* blocks until ANY child ends */
    if (r < 0) { cout << "Error: wait() failed: " << strerror(errno) << "\n"; return; }
    cout << "Parent: Child process finished." << endl;
    describeStatus(status);
    logOp("Module 6: wait() demo, child status " + to_string(WEXITSTATUS(status)));
}

static void syncWithWaitpid() {
    cout << "\n-------- waitpid() + exit(1) --------\n";
    pid_t pid = safeFork();
    if (pid < 0) { cout << "Error: fork() failed: " << strerror(errno) << "\n"; return; }
    if (pid == 0) {
        cout << "Child: Simulating a failed task..." << endl;
        sleep(1);
        cout << "Child: Terminating with error code 1." << endl;
        exit(1);                      /* non-zero = failure by convention */
    }
    cout << "Parent: Waiting for child " << pid << " with waitpid()..." << endl;
    int status;
    if (waitpid(pid, &status, 0) < 0) {
        cout << "Error: waitpid() failed: " << strerror(errno) << "\n";
        return;
    }
    describeStatus(status);
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
        cout << "Parent: the child reported a failure.\n";
    logOp("Module 6: waitpid() demo, child status " + to_string(WEXITSTATUS(status)));
}

static void orphanDemo() {
    cout << "\n-------- ORPHAN PROCESS --------\n";
    pid_t child = safeFork();
    if (child < 0) { cout << "Error: fork() failed.\n"; return; }
    if (child == 0) {
        pid_t gc = safeFork();
        if (gc < 0) exit(1);
        if (gc == 0) {
            /* GRANDCHILD: will outlive its parent and become an orphan. */
            cout << "Grandchild PID " << getpid() << ": my parent is " << getppid() << endl;
            sleep(2);                 /* by now the parent has exited */
            cout << "Grandchild PID " << getpid() << ": I am now an ORPHAN, my new parent is "
                 << getppid() << " (init/systemd adopted me)" << endl;
            exit(0);
        }
        cout << "Child PID " << getpid() << ": exiting NOW, leaving grandchild " << gc << " behind." << endl;
        exit(0);
    }
    int status;
    waitpid(child, &status, 0);
    cout << "Parent: child has exited; its running child (the grandchild) is now an orphan.\n" << flush;
    sleep(3);                         /* let the orphan finish printing */
    cout << "Orphan demo finished. (init reaps the orphan when it ends - no zombie is left.)\n";
    logOp("Module 6: orphan process demonstration");
}

static void zombieDemo() {
    cout << "\n-------- ZOMBIE PROCESS --------\n";
    pid_t pid = safeFork();
    if (pid < 0) { cout << "Error: fork() failed.\n"; return; }
    if (pid == 0) {
        cout << "Child PID " << getpid() << ": finishing immediately (exit(0))." << endl;
        exit(0);
    }
    sleep(1);                         /* parent deliberately does NOT wait yet */
    ProcInfo pi;
    if (readProc(pid, pi))
        cout << "Parent: child " << pid << " has exited but is still in the process table. State: "
             << pi.state << " (" << stateName(pi.state) << ")\n";
    cout << runCmd(("ps -o pid,ppid,stat,comm -p " + to_string(pid)).c_str()) << "\n";
    cout << "Parent: now calling waitpid() to reap the zombie...\n";
    int status;
    waitpid(pid, &status, 0);
    if (!readProc(pid, pi)) cout << "Zombie reaped - PID " << pid << " no longer exists.\n";
    logOp("Module 6: zombie process demonstration");
}

static void explainTermination() {
    cout << "\n-------- TERMINATION TYPES EXPLAINED --------\n"
            "NORMAL TERMINATION: a process finishes its work and calls exit(status) (or returns\n"
            "  from main). exit(0) = success, exit(1) = error. The parent collects the status\n"
            "  with wait()/waitpid(), and the kernel then removes the process completely.\n"
            "ORPHAN PROCESS: a child that is STILL RUNNING after its parent has terminated. The\n"
            "  kernel re-parents it to init/systemd (PID 1), which later reaps it. It is harmless.\n"
            "ZOMBIE PROCESS: a child that HAS FINISHED but whose parent has not yet called wait()\n"
            "  or waitpid(). It uses no CPU or memory but keeps a process-table entry (state Z)\n"
            "  holding its exit status until the parent reads it.\n";
    logOp("Module 6: displayed termination explanations");
}

static void terminationMenu() {
    cout << "\n-------- PROCESS TERMINATION AND SYNCHRONIZATION --------\n"
            "1. wait() with exit(0)\n"
            "2. waitpid() with exit(1)\n"
            "3. Orphan Process\n"
            "4. Zombie Process\n"
            "5. Explain Normal / Orphan / Zombie\n"
            "6. Back\n";
    switch (readInt("Enter choice: ", 1, 6)) {
        case 1: syncWithWait(); break;
        case 2: syncWithWaitpid(); break;
        case 3: orphanDemo(); break;
        case 4: zombieDemo(); break;
        case 5: explainTermination(); break;
        default: break;
    }
}

/* ========================================================================== */
/*  MODULE 7: FILE PERMISSIONS MANAGEMENT                                     */
/* ========================================================================== */

static void explainPermissions() {
    cout << "\nPermission meanings:\n"
            "  r (read,    4): view file contents / list a directory\n"
            "  w (write,   2): modify a file / add or remove entries in a directory\n"
            "  x (execute, 1): run a file as a program / enter a directory\n"
            "  Digits are Owner, Group, Others. Examples:\n"
            "  755 = rwxr-xr-x  owner full access, others read+execute\n"
            "  644 = rw-r--r--  owner read+write, others read only\n"
            "  700 = rwx------  only the owner has any access\n";
}

static bool validOctal(const string &s) {
    if (s.size() < 3 || s.size() > 4) return false;
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] < '0' || s[i] > '7') return false;
    return true;
}

static void permissionsMenu() {
    cout << "\n-------- FILE PERMISSIONS --------\n";
    string name;
    if (!askPath("Enter file name: ", name)) return;
    struct stat st;
    if (stat(name.c_str(), &st) != 0) {
        cout << "Error: " << strerror(errno) << "\n";
        logOp("Module 7: stat '" + name + "' FAILED: " + strerror(errno));
        return;
    }
    cout << "Current Permissions: " << octalStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n";
    explainPermissions();
    cout << "\n1. 755   2. 644   3. 700   4. Custom octal   5. Cancel\n";
    int c = readInt("Choose: ", 1, 5);
    if (c == 5) return;
    string oct;
    if (c == 1) oct = "755";
    else if (c == 2) oct = "644";
    else if (c == 3) oct = "700";
    else {
        oct = readLine("Enter new permissions: ");
        if (!validOctal(oct)) {
            cout << "Error: permissions must be 3-4 octal digits (0-7), e.g. 640.\n";
            return;
        }
    }
    mode_t mode = (mode_t)strtol(oct.c_str(), nullptr, 8);
    if (chmod(name.c_str(), mode) != 0) {
        cout << "Error: could not change permissions: " << strerror(errno) << "\n";
        logOp("Module 7: chmod " + oct + " '" + name + "' FAILED: " + strerror(errno));
        return;
    }
    cout << "Permissions updated successfully!\n";
    if (stat(name.c_str(), &st) == 0)
        cout << "New Permissions: " << octalStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n";
    logOp("Module 7: chmod " + oct + " '" + name + "'");
}

/* ========================================================================== */
/*  ADVANCED FEATURES                                                         */
/* ========================================================================== */

/* Read memory usage percentage from /proc/meminfo. Returns -1 on failure. */
static double memoryPercent() {
    ifstream f("/proc/meminfo");
    string key, unit;
    long long total = -1, avail = -1, val;
    while (f >> key >> val >> unit) {
        if (key == "MemTotal:") total = val;
        else if (key == "MemAvailable:") avail = val;
    }
    if (total <= 0 || avail < 0) return -1;
    return 100.0 * (double)(total - avail) / (double)total;
}

/* Read disk usage percentage of the working directory's filesystem. */
static double diskPercent() {
    struct statvfs sv;
    if (statvfs(".", &sv) != 0 || sv.f_blocks == 0) return -1;
    return 100.0 * (double)(sv.f_blocks - sv.f_bavail) / (double)sv.f_blocks;
}

/* Challenge 1: System Health Report (printed and saved to a file). */
static void healthReport() {
    ostringstream r;
    r << "======== SYSTEM HEALTH REPORT ========\n"
      << "Generated: " << nowString() << "\n"
      << "CPU: " << runCmd("lscpu | grep -m1 'Model name' | sed 's/.*: *//'") << "\n"
      << "CPU Load (1/5/15 min): " << runCmd("cut -d' ' -f1-3 /proc/loadavg") << "\n"
      << "Memory: " << runCmd("free -h | awk '/Mem:/ {print $3 \" used of \" $2}'") << "\n"
      << "Disk: " << runCmd("df -h . | awk 'NR==2 {print $5 \" used (\" $3 \" of \" $2 \")\"}'") << "\n"
      << "Uptime: " << runCmd("uptime -p") << "\n"
      << "======================================\n";
    cout << "\n" << r.str();
    ofstream f("health_report.txt");
    if (f) { f << r.str(); cout << "Report saved to health_report.txt\n"; }
    else cout << "Warning: could not save report file.\n";
    logOp("Advanced: generated system health report");
}

/* Challenge 2: Automatic Backup. */
static void autoBackup() {
    cout << "\n-------- AUTOMATIC BACKUP --------\n"
            "Enter files to back up one per line (blank line to finish).\n";
    int ok = 0, fail = 0;
    while (true) {
        string name = readLine("File: ");
        if (name.empty()) break;
        string err;
        if (!safePath(name, err)) { cout << "  Error: " << err << "\n"; fail++; continue; }
        string dest;
        if (backupFile(name, dest, err)) {
            cout << "  Backed up '" << name << "' -> '" << dest << "'\n";
            logOp("Advanced: backed up '" + name + "' -> '" + dest + "'");
            ok++;
        } else {
            cout << "  Error backing up '" << name << "': " << err << "\n";
            logOp("Advanced: backup of '" + name + "' FAILED: " + err);
            fail++;
        }
    }
    cout << "Backup finished: " << ok << " succeeded, " << fail << " failed.\n";
}

/* Challenge 3: Process Status Search. */
static void processStatusSearch() {
    string name = readLine("Enter process name: ");
    if (name.empty()) { cout << "Error: process name cannot be empty.\n"; return; }
    vector<ProcInfo> v = findProcs(name);
    if (v.empty()) { cout << "No process found matching '" << name << "'.\n"; }
    else {
        cout << "PID\tSTATUS\t\tNAME\n";
        for (size_t i = 0; i < v.size(); i++)
            cout << v[i].pid << "\t" << v[i].state << " (" << stateName(v[i].state) << ")\t" << v[i].name << "\n";
    }
    logOp("Advanced: process status search '" + name + "'");
}

/* Challenge 4: view the execution log. */
static void viewLog() {
    ifstream f(LOG_FILE);
    if (!f) { cout << "The log is empty.\n"; return; }
    cout << "\n-------- EXECUTION LOG (" << LOG_FILE << ") --------\n";
    string line;
    vector<string> lines;
    while (getline(f, line)) lines.push_back(line);
    size_t start = lines.size() > 25 ? lines.size() - 25 : 0;
    if (start > 0) cout << "(showing last 25 of " << lines.size() << " entries)\n";
    for (size_t i = start; i < lines.size(); i++) cout << lines[i] << "\n";
}

/* Challenge 5: Permission Analyzer. */
static void permissionAnalyzer() {
    string name;
    if (!askPath("Enter file name: ", name)) return;
    struct stat st;
    if (stat(name.c_str(), &st) != 0) { cout << "Error: " << strerror(errno) << "\n"; return; }
    cout << "\nPermissions for '" << name << "': " << octalStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n";
    cout << "         Read   Write  Execute\n";
    const char *who[3] = {"Owner ", "Group ", "Others"};
    mode_t bits[3][3] = {{S_IRUSR, S_IWUSR, S_IXUSR},
                         {S_IRGRP, S_IWGRP, S_IXGRP},
                         {S_IROTH, S_IWOTH, S_IXOTH}};
    for (int i = 0; i < 3; i++) {
        cout << who[i] << "   ";
        for (int j = 0; j < 3; j++) cout << ((st.st_mode & bits[i][j]) ? "Yes    " : "No     ");
        cout << "\n";
    }
    logOp("Advanced: analyzed permissions of '" + name + "'");
}

/* Challenge 6: Resource Warning. */
static void resourceWarning() {
    int memT = readInt("Memory warning threshold (%, 1-100): ", 1, 100);
    int diskT = readInt("Disk warning threshold (%, 1-100): ", 1, 100);
    double m = memoryPercent(), d = diskPercent();
    cout << "\nCurrent memory usage: ";
    if (m < 0) cout << "unavailable\n"; else printf("%.1f%%\n", m);
    cout << "Current disk usage:   ";
    if (d < 0) cout << "unavailable\n"; else printf("%.1f%%\n", d);
    bool warned = false;
    if (m >= memT) { cout << "WARNING: memory usage is above " << memT << "%!\n"; warned = true; }
    if (d >= diskT) { cout << "WARNING: disk usage is above " << diskT << "%!\n"; warned = true; }
    if (!warned) cout << "All resources are within the selected thresholds.\n";
    logOp(string("Advanced: resource check (mem>=") + to_string(memT) + "%, disk>=" + to_string(diskT) +
          "%) warned=" + (warned ? "yes" : "no"));
}

/* Challenge 7: Multiple Child Management (different exit codes, waitpid). */
static void multipleChildren() {
    int n = readInt("How many children (3-6)? ", 3, 6);
    cout << "\nCreating " << n << " children with different exit codes...\n";
    vector<pid_t> pids;
    for (int i = 0; i < n; i++) {
        pid_t pid = safeFork();
        if (pid < 0) { cout << "Error: fork() failed for child " << i + 1 << "\n"; continue; }
        if (pid == 0) {
            usleep(150000 * (unsigned)(n - i));   /* different run times */
            exit(i * 10);                          /* exit codes 0, 10, 20 ... */
        }
        pids.push_back(pid);
        cout << "Parent: started child " << i + 1 << " (PID " << pid << ", will exit with " << i * 10 << ")\n";
    }
    for (size_t i = 0; i < pids.size(); i++) {
        int status;
        if (waitpid(pids[i], &status, 0) < 0) { cout << "waitpid failed for PID " << pids[i] << "\n"; continue; }
        cout << "Result: PID " << pids[i] << " -> ";
        if (WIFEXITED(status)) cout << "exited with code " << WEXITSTATUS(status) << "\n";
        else if (WIFSIGNALED(status)) cout << "killed by signal " << WTERMSIG(status) << "\n";
    }
    logOp("Advanced: managed " + to_string(pids.size()) + " children with waitpid()");
}

/* Integration Challenge: Student File Processing System, one continuous run. */
static void integrationChallenge() {
    cout << "\n======== INTEGRATION CHALLENGE: STUDENT FILE PROCESSING SYSTEM ========\n";
    const string dir = "StudentRecords";
    const string file = dir + "/student.txt";
    string err;

    /* Step 1: create directory */
    cout << "\n[1/8] Creating directory '" << dir << "'...\n";
    if (mkdir(dir.c_str(), 0755) == 0) cout << "      Directory created.\n";
    else if (errno == EEXIST) cout << "      Directory already exists - reusing it.\n";
    else { cout << "      FAILED: " << strerror(errno) << "\n"; logOp("Integration: mkdir FAILED"); return; }

    /* Step 2: create file (truncate/overwrite if present so the run is repeatable) */
    cout << "[2/8] Creating file '" << file << "'...\n";
    int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { cout << "      FAILED: " << strerror(errno) << "\n"; logOp("Integration: create file FAILED"); return; }
    const char *content = "Name: Sample Student\nCourse: Operating Systems\nStatus: Enrolled\n";
    if (write(fd, content, strlen(content)) < 0) cout << "      Warning: write failed: " << strerror(errno) << "\n";
    close(fd);
    cout << "      File created with sample student data.\n";

    /* Step 3: chmod 644 */
    cout << "[3/8] Setting permission 644...\n";
    if (chmod(file.c_str(), 0644) != 0) {
        cout << "      FAILED: " << strerror(errno) << "\n";
        logOp("Integration: chmod FAILED");
        return;
    }
    struct stat st;
    if (stat(file.c_str(), &st) == 0)
        cout << "      Permissions now " << octalStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n";

    /* Check the helper program exists before forking. */
    if (access(HELPER_PROGRAM.c_str(), X_OK) != 0) {
        cout << "Error: helper program '" << HELPER_PROGRAM << "' not found. Build it first with 'make'.\n";
        logOp("Integration: helper program missing");
        return;
    }

    /* Step 4: fork */
    cout << "[4/8] Creating child process with fork()...\n" << flush;
    pid_t pid = safeFork();
    if (pid < 0) { cout << "      FAILED: " << strerror(errno) << "\n"; return; }

    if (pid == 0) {
        /* Step 5: exec() a separate program in the child */
        cout << "[5/8] Child PID " << getpid() << ": executing '" << HELPER_PROGRAM << "' with execl()...\n" << flush;
        execl(HELPER_PROGRAM.c_str(), "student_helper", file.c_str(), (char *)nullptr);
        cout << "      exec() failed: " << strerror(errno) << endl;
        _exit(127);
    }

    /* Step 6: parent waits */
    cout << "[6/8] Parent PID " << getpid() << ": waiting for child " << pid << " with waitpid()...\n" << flush;
    int status;
    if (waitpid(pid, &status, 0) < 0) { cout << "      waitpid() failed: " << strerror(errno) << "\n"; return; }

    /* Step 7: final process status */
    cout << "[7/8] Final process status:\n";
    cout << "      Child PID: " << pid << "\n      ";
    describeStatus(status);
    cout << "      Result: " << ((WIFEXITED(status) && WEXITSTATUS(status) == 0) ? "SUCCESS" : "FAILURE") << "\n";

    /* Step 8: backup */
    cout << "[8/8] Creating backup of the student file...\n";
    string dest;
    if (backupFile(file, dest, err)) cout << "      Backup created: " << dest << "\n";
    else cout << "      Backup FAILED: " << err << "\n";

    cout << "\nIntegration Challenge completed!\n";
    logOp("Integration: full Student File Processing sequence completed, child status " +
          to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1));
}

static void advancedFeatures() {
    cout << "\n-------- ADVANCED FEATURES --------\n"
            "1. System Health Report\n"
            "2. Automatic Backup\n"
            "3. Process Status Search\n"
            "4. View Execution Log\n"
            "5. Permission Analyzer\n"
            "6. Resource Warning\n"
            "7. Multiple Child Management\n"
            "8. Integration Challenge (Student File Processing)\n"
            "9. Back\n";
    switch (readInt("Enter choice: ", 1, 9)) {
        case 1: healthReport(); break;
        case 2: autoBackup(); break;
        case 3: processStatusSearch(); break;
        case 4: viewLog(); break;
        case 5: permissionAnalyzer(); break;
        case 6: resourceWarning(); break;
        case 7: multipleChildren(); break;
        case 8: integrationChallenge(); break;
        default: break;
    }
}

/* ========================================================================== */
/*  MAIN MENU                                                                 */
/* ========================================================================== */

int main() {
    logOp("Toolkit started");
    while (true) {
        cout << "\n========================================\n"
                " LINUX SYSTEM ADMINISTRATION TOOLKIT\n"
                "========================================\n"
                "1. System Information\n"
                "2. Process Monitoring\n"
                "3. File and Directory Management\n"
                "4. Process Creation (fork)\n"
                "5. Process Execution (exec)\n"
                "6. Process Termination and Synchronization\n"
                "7. File Permissions Management\n"
                "8. Advanced Features\n"
                "9. Exit\n";
        int choice = readInt("Enter choice: ", -1000000, 1000000);
        switch (choice) {
            case 1: showSystemInfo(); break;
            case 2: processMonitoring(); break;
            case 3: fileManagement(); break;
            case 4: processCreation(); break;
            case 5: processExecution(); break;
            case 6: terminationMenu(); break;
            case 7: permissionsMenu(); break;
            case 8: advancedFeatures(); break;
            case 9:
                cout << "Goodbye!\n";
                logOp("Toolkit exited");
                return 0;
            default:
                cout << "Invalid choice. Please select an option from 1 to 9.\n";
        }
    }
}
