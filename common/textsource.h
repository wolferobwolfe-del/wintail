/*
 * textsource.h - line-indexed text buffer for the pagers.  Reads a file,
 * standard input (pipe, read on a background thread so the pager stays
 * responsive) or an in-memory string.  UTF-16 files (with a BOM) are
 * converted to UTF-8; a UTF-8 BOM is dropped.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 * Program Written by Robert Wolfe <rwolfe@twc.com>
 * Support BBS - <http://brinkbbs.org>
 */
#ifndef LW_TEXTSOURCE_H
#define LW_TEXTSOURCE_H

#include "util.h"
#include "console.h"

#include <thread>
#include <mutex>
#include <atomic>
#include <memory>

namespace lw {

class TextSource {
public:
    std::string name;           /* display name (UTF-8) */
    std::wstring wname;         /* file name ("" for stdin / memory) */
    bool isStdin = false;
    bool isMemory = false;

    ~TextSource() { close(); }

    bool open_file(const std::wstring &fn, std::string &errmsg)
    {
        wname = fn;
        name = to_utf8(fn);
        DWORD attr = GetFileAttributesW(fn.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            errmsg = name + " is a directory";
            return false;
        }
        h_ = CreateFileW(fn.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) {
            h_ = nullptr;
            errmsg = name + ": " + win_error(GetLastError());
            return false;
        }
        if (GetFileType(h_) != FILE_TYPE_DISK) {
            /* a device or named pipe: treat like a stream */
            start_reader(h_, true);
            return true;
        }
        poll();
        return true;
    }

    void open_stdin()
    {
        isStdin = true;
        name = "(standard input)";
        HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
        if (GetFileType(h) == FILE_TYPE_DISK) { h_ = h; ownsHandle_ = false; poll(); return; }
        start_reader(h, false);
    }

    void open_memory(const std::string &nm, const std::string &text)
    {
        isMemory = true;
        name = nm;
        append(text.data(), text.size());
        eof_ = true;
    }

    void close()
    {
        if (thread_.joinable()) {
            sh_->stop = true;
            /* the reader may be blocked in ReadFile on a pipe; it finishes
             * when the writer closes.  Detach so exit is never delayed. */
            thread_.detach();
        }
        if (h_ && ownsHandle_) CloseHandle(h_);
        h_ = nullptr;
    }

    /* Pull in any new data.  Returns true if anything changed.  For files
     * this also notices growth (follow mode) and truncation. */
    bool poll()
    {
        if (isMemory) return false;
        if (streaming_) {
            std::string chunk;
            bool e;
            {
                std::lock_guard<std::mutex> lk(sh_->mu);
                chunk.swap(sh_->pending);
                e = sh_->eof;
            }
            bool changed = !chunk.empty() || (e && !eof_);
            if (!chunk.empty()) append(chunk.data(), chunk.size());
            if (e) { flush_carry(); eof_ = true; }
            return changed;
        }
        if (!h_) return false;
        LARGE_INTEGER li;
        if (!GetFileSizeEx(h_, &li)) return false;
        unsigned long long size = (unsigned long long)li.QuadPart;
        if (size < filePos_) { reset(); }
        if (size == filePos_) { eof_ = true; return false; }
        LARGE_INTEGER off;
        off.QuadPart = (LONGLONG)filePos_;
        SetFilePointerEx(h_, off, nullptr, FILE_BEGIN);
        std::vector<char> buf(256 * 1024);
        bool changed = false;
        while (filePos_ < size) {
            DWORD want = (DWORD)std::min<unsigned long long>(buf.size(), size - filePos_), got = 0;
            if (!ReadFile(h_, buf.data(), want, &got, nullptr) || got == 0) break;
            filePos_ += got;
            append(buf.data(), got);
            changed = true;
        }
        flush_carry();
        eof_ = true;
        return changed;
    }

    /* Re-read a file from scratch (less 'R'). */
    void reload()
    {
        if (streaming_ || isMemory || !h_) return;
        reset();
        poll();
    }

    bool is_stream() const { return streaming_; }
    bool complete() const { return eof_; }          /* all data seen (so far) */
    size_t bytes() const { return data_.size(); }
    unsigned long long file_bytes() const { return streaming_ ? 0 : filePos_; }

    /* number of lines, counting an unterminated last line */
    size_t line_count() const
    {
        size_t n = starts_.size();
        if (starts_.back() == data_.size()) --n;     /* nothing after the last newline */
        return n;
    }
    /* number of newline-terminated lines */
    size_t complete_lines() const { return starts_.size() - 1; }

    size_t line_offset(size_t i) const { return i < starts_.size() ? starts_[i] : data_.size(); }

    std::string line(size_t i) const
    {
        if (i >= line_count()) return std::string();
        size_t b = starts_[i];
        size_t e = i + 1 < starts_.size() ? starts_[i + 1] - 1 : data_.size();
        if (e > b && data_[e - 1] == '\r') --e;
        return data_.substr(b, e - b);
    }

private:
    HANDLE h_ = nullptr;
    bool ownsHandle_ = true;
    unsigned long long filePos_ = 0;
    std::string data_;
    std::vector<size_t> starts_{0};
    bool eof_ = false;

    /* encoding detection */
    bool bomChecked_ = false;
    int enc_ = 0;               /* 0 UTF-8, 1 UTF-16LE, 2 UTF-16BE */
    std::string carry_;         /* bytes held for BOM detection / odd UTF-16 */

    /* streaming */
    bool streaming_ = false;
    struct Shared {
        std::mutex mu;
        std::string pending;
        bool eof = false;
        std::atomic<bool> stop{false};
    };
    std::thread thread_;
    std::shared_ptr<Shared> sh_;

    void reset()
    {
        data_.clear();
        starts_.assign(1, 0);
        filePos_ = 0;
        bomChecked_ = false;
        enc_ = 0;
        carry_.clear();
        eof_ = false;
    }

    void start_reader(HANDLE h, bool owns)
    {
        streaming_ = true;
        sh_ = std::make_shared<Shared>();
        /* The reader owns nothing but the shared block, so it is safe even
         * if it is still blocked in ReadFile when the pager exits. */
        h_ = nullptr;
        ownsHandle_ = false;
        std::shared_ptr<Shared> sh = sh_;
        thread_ = std::thread([sh, h, owns]() {
            std::vector<char> buf(64 * 1024);
            for (;;) {
                DWORD got = 0;
                if (sh->stop) break;
                if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr) || got == 0) break;
                std::lock_guard<std::mutex> lk(sh->mu);
                sh->pending.append(buf.data(), got);
            }
            if (owns) CloseHandle(h);
            std::lock_guard<std::mutex> lk(sh->mu);
            sh->eof = true;
        });
    }

    void index_from(size_t from)
    {
        for (;;) {
            size_t p = data_.find('\n', from);
            if (p == std::string::npos) break;
            starts_.push_back(p + 1);
            from = p + 1;
        }
    }

    void append_utf8(const char *p, size_t n)
    {
        size_t old = data_.size();
        data_.append(p, n);
        index_from(old);
    }

    void append(const char *p, size_t n)
    {
        if (!bomChecked_) {
            carry_.append(p, n);
            if (carry_.size() < 3) return;   /* wait for enough bytes (flush_carry finishes) */
            bomChecked_ = true;
            std::string c;
            c.swap(carry_);
            if (c.size() >= 2 && (unsigned char)c[0] == 0xFF && (unsigned char)c[1] == 0xFE) { enc_ = 1; c.erase(0, 2); }
            else if (c.size() >= 2 && (unsigned char)c[0] == 0xFE && (unsigned char)c[1] == 0xFF) { enc_ = 2; c.erase(0, 2); }
            else if (c.size() >= 3 && (unsigned char)c[0] == 0xEF && (unsigned char)c[1] == 0xBB && (unsigned char)c[2] == 0xBF) c.erase(0, 3);
            if (!c.empty()) append(c.data(), c.size());
            return;
        }
        if (enc_ == 0) { append_utf8(p, n); return; }
        carry_.append(p, n);
        std::string out;
        size_t i = 0;
        while (i + 1 < carry_.size()) {
            unsigned u = enc_ == 1 ? ((unsigned char)carry_[i] | ((unsigned char)carry_[i + 1] << 8))
                                   : (((unsigned char)carry_[i] << 8) | (unsigned char)carry_[i + 1]);
            if (u >= 0xD800 && u <= 0xDBFF) {
                if (i + 3 >= carry_.size()) break;            /* need the low surrogate */
                unsigned l = enc_ == 1 ? ((unsigned char)carry_[i + 2] | ((unsigned char)carry_[i + 3] << 8))
                                       : (((unsigned char)carry_[i + 2] << 8) | (unsigned char)carry_[i + 3]);
                if (l >= 0xDC00 && l <= 0xDFFF) {
                    Console::append_utf8(out, 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00));
                    i += 4;
                    continue;
                }
                u = 0xFFFD;
            } else if (u >= 0xDC00 && u <= 0xDFFF) u = 0xFFFD;
            Console::append_utf8(out, u);
            i += 2;
        }
        carry_.erase(0, i);
        append_utf8(out.data(), out.size());
    }

    void flush_carry()
    {
        if (!bomChecked_ && !carry_.empty()) {
            bomChecked_ = true;
            std::string c;
            c.swap(carry_);
            append(c.data(), c.size());
        }
    }
};

} /* namespace lw */

#endif
