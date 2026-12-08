#include "sha1.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace fs = std::filesystem;
using std::string;
using Tree = std::map<string, string>;
const fs::path metadata = ".gitlet";

[[noreturn]] void fail(const string& reason) { throw std::runtime_error(reason); }

bool valid_name(const string& name) {
    return !name.empty() && name != "." && name != ".." && name != ".gitlet" && name != ".git" &&
        name.find_first_of("/\\\r\n") == string::npos && name.find('\0') == string::npos;
}

bool valid_id(const string& id, std::size_t size = 40) {
    return id.size() == size && id.find_first_not_of("0123456789abcdef") == string::npos;
}

string read(const fs::path& path) {
    if (!fs::is_regular_file(fs::symlink_status(path))) fail("Expected a regular file: " + path.string());
    std::ifstream in(path, std::ios::binary);
    if (!in) fail("Cannot read " + path.string());
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad() || buffer.bad()) fail("Read failed for " + path.string());
    return buffer.str();
}

void write_atomic(const fs::path& path, const string& bytes) {
    string name = (path.parent_path() / ".gitlet-write-XXXXXX").string();
    std::vector<char> temp(name.begin(), name.end());
    temp.push_back(0);
    int fd = mkstemp(temp.data());
    if (fd < 0) fail("Cannot create temporary file for " + path.string());
    std::size_t done = 0;
    while (done < bytes.size()) {
        auto count = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        done += static_cast<std::size_t>(count);
    }
    const bool flushed = done == bytes.size() && fsync(fd) == 0;
    const int closed = close(fd);
    if (!flushed || closed != 0 || ::rename(temp.data(), path.c_str()) != 0) {
        ::unlink(temp.data());
        fail("Cannot save " + path.string());
    }
}

class Lock {
    int fd_;
public:
    explicit Lock(const fs::path& path) : fd_(open(path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW, 0600)) {
        if (fd_ < 0) fail("Cannot open repository lock.");
        if (flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            close(fd_);
            fail("Repository is busy.");
        }
    }
    ~Lock() { close(fd_); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

struct Commit {
    string parent, merged, message;
    long long time = 0;
    Tree files;
};

void put_tree(std::ostream& out, const Tree& tree) {
    out << tree.size() << '\n';
    for (const auto& [key, value] : tree) out << std::quoted(key) << ' ' << value << '\n';
}

Tree get_tree(std::istream& in, bool deletions = false) {
    std::size_t count;
    if (!(in >> count) || count > 1000000) fail("Invalid tree size.");
    Tree tree;
    for (std::size_t i = 0; i < count; ++i) {
        string key, value;
        if (!(in >> std::quoted(key) >> value) || !valid_name(key) ||
            (!valid_id(value) && !(deletions && value == "-")) ||
            !tree.emplace(key, value).second) fail("Invalid tree entry.");
    }
    return tree;
}

string serialize(const Commit& c) {
    std::ostringstream out;
    out << "GITLET-COMMIT-1\n" << std::quoted(c.parent) << ' ' << std::quoted(c.merged) << ' '
        << c.time << ' ' << std::quoted(c.message) << '\n';
    put_tree(out, c.files);
    return out.str();
}

string value(const Tree& tree, const string& key) {
    auto i = tree.find(key);
    return i == tree.end() ? string{} : i->second;
}

struct State {
    string branch = "master";
    Tree branches, stage;
};

State load_state() {
    std::istringstream in(read(metadata / "state"));
    string magic;
    State s;
    if (!(in >> magic >> std::quoted(s.branch)) || magic != "GITLET-STATE-1") fail("Invalid repository state.");
    s.branches = get_tree(in);
    s.stage = get_tree(in, true);
    if (!s.branches.count(s.branch) || (in >> magic)) fail("Invalid repository state.");
    return s;
}

void save(const State& s) {
    std::ostringstream out;
    out << "GITLET-STATE-1\n" << std::quoted(s.branch) << '\n';
    put_tree(out, s.branches);
    put_tree(out, s.stage);
    write_atomic(metadata / "state", out.str());
}

class Repository {
    State state_;

    static void store(const char* folder, const string& id, const string& bytes) {
        auto path = metadata / folder / id;
        if (fs::exists(fs::symlink_status(path))) {
            if (read(path) != bytes) fail("Existing object differs: " + id);
        } else write_atomic(path, bytes);
    }

    static string object(const char* folder, const string& id) {
        if (!valid_id(id)) fail("Invalid object ID.");
        auto bytes = read(metadata / folder / id);
        if (sha1(bytes) != id) fail("Corrupt object: " + id);
        return bytes;
    }

    static Commit commit_at(const string& id) {
        std::istringstream in(object("commits", id));
        string magic;
        Commit c;
        if (!(in >> magic >> std::quoted(c.parent) >> std::quoted(c.merged) >> c.time >> std::quoted(c.message)) ||
            magic != "GITLET-COMMIT-1" || (!c.parent.empty() && !valid_id(c.parent)) ||
            (!c.merged.empty() && !valid_id(c.merged))) fail("Invalid commit object.");
        c.files = get_tree(in);
        if (in >> magic) fail("Invalid commit object.");
        return c;
    }

    static string store_commit(const Commit& c) {
        auto bytes = serialize(c);
        auto id = sha1(bytes);
        store("commits", id, bytes);
        return id;
    }

    static string blob(const string& id) { return object("blobs", id); }
    static string store_blob(const string& bytes) {
        auto id = sha1(bytes);
        store("blobs", id, bytes);
        return id;
    }

    string head() const { return state_.branches.at(state_.branch); }
    Commit current() const { return commit_at(head()); }

    static std::vector<string> commits() {
        std::vector<string> ids;
        for (const auto& file : fs::directory_iterator(metadata / "commits")) {
            auto id = file.path().filename().string();
            if (valid_id(id)) ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    static string resolve(const string& prefix) {
        if (prefix.size() < 4 || prefix.size() > 40 || !valid_id(prefix, prefix.size()))
            fail("No commit with that id exists.");
        string result;
        for (const auto& id : commits()) {
            if (id.compare(0, prefix.size(), prefix) != 0) continue;
            if (!result.empty()) fail("Ambiguous commit ID.");
            result = id;
        }
        if (result.empty()) fail("No commit with that id exists.");
        return result;
    }

    static std::optional<string> working(const string& name) {
        const auto status = fs::symlink_status(name);
        if (status.type() == fs::file_type::not_found) return std::nullopt;
        return read(name);
    }

    struct Change { string name; std::optional<string> before, after; };

    static void set_file(const string& name, const std::optional<string>& content) {
        if (content) write_atomic(name, *content);
        else fs::remove(name);
    }

    static void transact(const std::vector<Change>& changes, const State& next) {
        std::size_t done = 0;
        try {
            for (const auto& c : changes) {
                set_file(c.name, c.after);
                ++done;
            }
            save(next);
        } catch (...) {
            try {
                while (done > 0) {
                    const auto& c = changes[--done];
                    set_file(c.name, c.before);
                }
            } catch (...) { fail("Rollback could not complete. Inspect the working directory before continuing."); }
            throw;
        }
    }

    static std::set<string> paths(const Tree& first, const Tree& second, const Tree& third = {}) {
        std::set<string> result;
        for (const auto* tree : {&first, &second, &third})
            for (const auto& [key, id] : *tree) result.insert(key);
        return result;
    }

    static std::vector<Change> plan(const Tree& old_tree, const Tree& new_tree) {
        std::vector<Change> changes;
        for (const auto& name : paths(old_tree, new_tree)) {
            auto old_id = value(old_tree, name), new_id = value(new_tree, name);
            if (old_id == new_id) continue;
            auto before = working(name);
            if (before && old_id.empty()) fail("Untracked file would be overwritten: " + name);
            if (!old_id.empty() && (!before || sha1(*before) != old_id))
                fail("Working file has local changes: " + name);
            std::optional<string> after;
            if (!new_id.empty()) after = blob(new_id);
            changes.push_back({name, std::move(before), std::move(after)});
        }
        return changes;
    }

    void require_no_stage() const {
        if (!state_.stage.empty()) fail("You have uncommitted changes in the staging area.");
    }

    static std::map<string, int> ancestors(const string& start) {
        std::map<string, int> distance{{start, 0}};
        std::queue<string> next;
        next.push(start);
        while (!next.empty()) {
            auto id = next.front();
            next.pop();
            auto c = commit_at(id);
            for (const auto& parent : {c.parent, c.merged})
                if (!parent.empty() && distance.emplace(parent, distance.at(id)+1).second) next.push(parent);
        }
        return distance;
    }

    static string merge_base(const std::map<string, int>& left, const std::map<string, int>& right) {
        std::set<string> common, dominated;
        for (const auto& [id, dist] : left) if (right.count(id)) common.insert(id);
        std::queue<string> todo;
        std::set<string> visited;
        auto push_parents = [&](const string& id) {
            auto c = commit_at(id);
            for (const auto& p : {c.parent, c.merged})
                if (!p.empty() && visited.insert(p).second) todo.push(p);
        };
        for (const auto& id : common) push_parents(id);
        while (!todo.empty()) {
            auto id = todo.front();
            todo.pop();
            if (common.count(id)) dominated.insert(id);
            push_parents(id);
        }
        string best;
        for (const auto& id : common) {
            if (dominated.count(id)) continue;
            if (best.empty() || std::make_tuple(std::max(left.at(id),right.at(id)),left.at(id)+right.at(id),id) <
                std::make_tuple(std::max(left.at(best),right.at(best)),left.at(best)+right.at(best),best)) best = id;
        }
        if (best.empty()) fail("No common ancestor.");
        return best;
    }

    static long long now() { return std::time(nullptr); }

    static void show(const string& id, const Commit& c) {
        std::cout << "===\ncommit " << id << '\n';
        if (!c.merged.empty()) std::cout << "Merge: " << c.parent.substr(0,7) << ' ' << c.merged.substr(0,7) << '\n';
        std::time_t t = c.time;
        std::tm date{};
        if (!gmtime_r(&t,&date)) fail("Invalid commit timestamp.");
        std::cout << "Date: " << std::put_time(&date,"%a %b %d %H:%M:%S %Y +0000")
                  << '\n' << c.message << "\n\n";
    }

public:
    explicit Repository(State state) : state_(std::move(state)) {}

    static void init() {
        if (!fs::create_directory(metadata)) fail("A Gitlet version-control system already exists in the current directory.");
        try {
            fs::create_directory(metadata / "blobs");
            fs::create_directory(metadata / "commits");
            Lock lock(metadata / "lock");
            State seed;
            seed.branches[seed.branch] = store_commit(Commit{"","","initial commit",0,{}});
            save(seed);
        } catch (...) { fs::remove_all(metadata); throw; }
        std::cout << "Initialized Gitlet repository.\n";
    }

    void add(const string& name) {
        if (!valid_name(name)) fail("Expected a top-level filename.");
        auto content = working(name);
        if (!content) fail("File does not exist.");
        auto id = sha1(*content);
        if (value(current().files, name) == id) state_.stage.erase(name);
        else state_.stage[name] = store_blob(*content);
        save(state_);
    }

    void remove(const string& name) {
        if (!valid_name(name)) fail("Expected a top-level filename.");
        const bool tracked = current().files.count(name);
        if (!tracked && !state_.stage.erase(name)) fail("No reason to remove the file.");
        std::vector<Change> changes;
        if (tracked) {
            state_.stage[name] = "-";
            auto before = working(name);
            if (before) changes.push_back({name, std::move(before), std::nullopt});
        }
        transact(changes, state_);
    }

    void commit(const string& message) {
        if (message.find_first_not_of(" \t\r\n") == string::npos) fail("Please enter a commit message.");
        if (state_.stage.empty()) fail("No changes added to the commit.");
        auto files = current().files;
        for (const auto& [name, id] : state_.stage) {
            if (id == "-") files.erase(name);
            else { blob(id); files[name] = id; }
        }
        state_.branches[state_.branch] = store_commit({head(),"",message,now(),files});
        state_.stage.clear();
        save(state_);
    }

    void log(bool global) const {
        if (global) {
            for (const auto& id : commits()) show(id, commit_at(id));
            return;
        }
        for (auto id = head(); !id.empty();) {
            auto c = commit_at(id);
            show(id,c);
            id = c.parent;
        }
    }

    void find(const string& message) const {
        bool found = false;
        for (const auto& id : commits()) {
            if (commit_at(id).message != message) continue;
            found = true;
            std::cout << id << '\n';
        }
        if (!found) fail("Found no commit with that message.");
    }

    void status() const {
        auto tree = current().files;
        std::cout << "=== Branches ===\n";
        for (const auto& [name,id] : state_.branches) std::cout << (name == state_.branch ? "*" : "") << name << '\n';
        std::cout << "\n=== Staged Files ===\n";
        for (const auto& [name,id] : state_.stage) if (id != "-") std::cout << name << '\n';
        std::cout << "\n=== Removed Files ===\n";
        for (const auto& [name,id] : state_.stage) if (id == "-") std::cout << name << '\n';
        std::cout << "\n=== Modifications Not Staged For Commit ===\n";
        for (const auto& name : paths(tree,state_.stage)) {
            auto expected = value(state_.stage,name);
            if (expected == "-") continue;
            if (expected.empty()) expected = value(tree,name);
            auto type = fs::symlink_status(name);
            if (type.type() == fs::file_type::not_found) std::cout << name << " (deleted)\n";
            else if (!fs::is_regular_file(type) || sha1(read(name)) != expected) std::cout << name << " (modified)\n";
        }
        std::set<string> untracked;
        for (const auto& f : fs::directory_iterator(".")) {
            auto name = f.path().filename().string();
            auto stage = value(state_.stage,name);
            if (valid_name(name) && !fs::is_directory(f.symlink_status()) &&
                (stage == "-" || (stage.empty() && !tree.count(name)))) untracked.insert(name);
        }
        std::cout << "\n=== Untracked Files ===\n";
        for (const auto& name : untracked) std::cout << name << '\n';
        std::cout << '\n';
    }

    void checkout_file(const string& name, const string& id = {}) const {
        if (!valid_name(name)) fail("Expected a top-level filename.");
        auto oid = value((id.empty() ? current() : commit_at(resolve(id))).files,name);
        if (oid.empty()) fail("File does not exist in that commit.");
        working(name);  // Never replace a directory, symlink, or device.
        write_atomic(name,blob(oid));
    }

    void branch(const string& name, bool remove) {
        if (!valid_name(name) || name.front() == '-') fail("Invalid branch name.");
        if (remove) {
            if (name == state_.branch) fail("Cannot remove the current branch.");
            if (!state_.branches.erase(name)) fail("A branch with that name does not exist.");
        } else if (!state_.branches.emplace(name,head()).second) fail("A branch with that name already exists.");
        save(state_);
    }

    void move_to(const string& target, bool switch_branch) {
        require_no_stage();
        auto id = switch_branch ? value(state_.branches,target) : resolve(target);
        if (id.empty()) fail("No such branch exists.");
        if (switch_branch && target == state_.branch) fail("No need to checkout the current branch.");
        auto changes = plan(current().files,commit_at(id).files);
        if (switch_branch) state_.branch = target;
        else state_.branches[state_.branch] = id;
        transact(changes,state_);
    }

    void merge(const string& branch) {
        require_no_stage();
        auto other = value(state_.branches,branch);
        if (other.empty()) fail("A branch with that name does not exist.");
        if (state_.branch == branch) fail("Cannot merge a branch with itself.");
        auto original = head();
        auto left = ancestors(original), right = ancestors(other);
        if (left.count(other)) { std::cout << "Given branch is an ancestor of the current branch.\n"; return; }
        auto ours = current().files, theirs = commit_at(other).files;
        if (right.count(original)) {
            state_.branches[state_.branch] = other;
            transact(plan(ours,theirs),state_);
            std::cout << "Current branch fast-forwarded.\n";
            return;
        }
        auto base = commit_at(merge_base(left,right)).files;
        Tree merged = ours;
        bool conflict = false;
        for (const auto& name : paths(base,ours,theirs)) {
            auto a = value(base,name), b = value(ours,name), c = value(theirs,name);
            if (b == c || a == c) continue;
            if (a == b) {
                if (c.empty()) merged.erase(name);
                else merged[name] = c;
                continue;
            }
            auto before = b.empty() ? string{} : blob(b), after = c.empty() ? string{} : blob(c);
            if (before.find('\0') != string::npos || after.find('\0') != string::npos)
                fail("Binary merge conflict: " + name);
            auto line = [](const string& bytes) { return bytes.empty() || bytes.back() == '\n' ? bytes : bytes + '\n'; };
            merged[name] = store_blob("<<<<<<< HEAD\n" + line(before) + "=======\n" + line(after) + ">>>>>>>\n");
            conflict = true;
        }
        auto changes = plan(ours,merged);
        auto message = "Merged " + branch + " into " + state_.branch + ".";
        state_.branches[state_.branch] = store_commit({original,other,message,now(),merged});
        transact(changes,state_);
        if (conflict) std::cout << "Encountered a merge conflict.\n";
    }
};

int main(int argc, char** argv) {
    try {
        std::vector<string> args(argv+1,argv+argc);
        if (args.empty() || args[0] == "help" || args[0] == "--help") {
            std::cout << "gitlet init | add FILE | rm FILE | commit MESSAGE | log | global-log | find MESSAGE | status\n"
                "gitlet branch NAME | rm-branch NAME | checkout NAME | checkout -- FILE\n"
                "gitlet checkout ID -- FILE | reset ID | merge NAME\n";
            return args.empty() ? 1 : 0;
        }
        const auto& cmd = args[0];
        auto count = [&](std::size_t n) { if (args.size() != n) fail("Incorrect operands."); };
        if (cmd == "init") { count(1); Repository::init(); return 0; }
        if (!fs::is_directory(fs::symlink_status(metadata))) fail("Not in an initialized Gitlet directory.");
        Lock lock(metadata / "lock");
        Repository repo(load_state());
        if (cmd == "add") { count(2); repo.add(args[1]); }
        else if (cmd == "rm") { count(2); repo.remove(args[1]); }
        else if (cmd == "commit") { count(2); repo.commit(args[1]); }
        else if (cmd == "log" || cmd == "global-log") { count(1); repo.log(cmd == "global-log"); }
        else if (cmd == "find") { count(2); repo.find(args[1]); }
        else if (cmd == "status") { count(1); repo.status(); }
        else if (cmd == "branch" || cmd == "rm-branch") { count(2); repo.branch(args[1],cmd == "rm-branch"); }
        else if (cmd == "checkout") {
            if (args.size() == 3 && args[1] == "--") repo.checkout_file(args[2]);
            else if (args.size() == 4 && args[2] == "--") repo.checkout_file(args[3],args[1]);
            else { count(2); repo.move_to(args[1],true); }
        }
        else if (cmd == "reset") { count(2); repo.move_to(args[1],false); }
        else if (cmd == "merge") { count(2); repo.merge(args[1]); }
        else fail("No command with that name exists.");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
