// source_map -- SourceMap.h: which source line an address came from.
//
// What each section protects:
//   1. a cc65 debug file: records in ANY order, a line with several spans, a
//      segment that does not start at zero, quoted names with a comma;
//   2. who wins an address: C over assembly over a macro body, and the first
//      of equal rank;
//   3. an ACME report: the fixed columns, rows that emit nothing, an included
//      file and the return to its parent, the text carried by the report;
//   4. sniffing by content, never by extension, and the refusals;
//   5. the source text of a cc65 map, and how a line is shown.

#include "SourceMap.h"

#include <cassert>
#include <cstdio>
#include <string>

namespace sm = pom1::srcmap;

int main()
{
    // ---- 1: cc65 ------------------------------------------------------------------
    {
        // Lines BEFORE the spans and segments they name: ld65 writes them in
        // its own order, and nothing says it stays that way.
        const std::string dbg =
            "version\tmajor=2,minor=0\n"
            "info\tcsym=0,file=2,lib=0,line=6,mod=1,scope=1,seg=2,span=5\n"
            "line\tid=0,file=0,line=12,span=1\n"
            "line\tid=1,file=0,line=13,span=2\n"
            "line\tid=2,file=1,line=4,span=3+4\n"
            "line\tid=3,file=0,line=40\n"                      // no span: emits nothing
            "file\tid=0,name=\"main.s\",size=812,mtime=0x65000000,mod=0\n"
            "file\tid=1,name=\"lib/a,b.inc\",size=90,mtime=0x65000000,mod=0\n"
            "span\tid=1,seg=0,start=0,size=2\n"
            "span\tid=2,seg=0,start=2,size=3\n"
            "span\tid=3,seg=0,start=5,size=1\n"
            "span\tid=4,seg=1,start=16,size=2\n"
            "seg\tid=0,name=\"CODE\",start=0x000280,size=0x0040,addrsize=absolute,type=ro,oname=\"prog.bin\",ooffs=0\n"
            "seg\tid=1,name=\"RODATA\",start=0x0002C0,size=0x0020,addrsize=absolute,type=ro\n";
        sm::Map m;
        assert(sm::parseCc65Dbg(dbg, m) && m.error.empty());
        assert(m.files.size() == 2 && m.files[0] == "main.s" && m.files[1] == "lib/a,b.inc" && "a comma in quotes");
        assert(m.at.size() == 4);
        assert(m.find(0x0280) && m.find(0x0280)->file == 0 && m.find(0x0280)->line == 12);
        assert(m.find(0x0282) && m.find(0x0282)->line == 13);
        assert(m.find(0x0285) && m.find(0x0285)->file == 1 && m.find(0x0285)->line == 4 && "the first span");
        assert(m.find(0x02D0) && m.find(0x02D0)->file == 1 && m.find(0x02D0)->line == 4 && "and the second, in another segment");
        assert(!m.find(0x0281) && !m.find(0x0000) && "only an instruction's FIRST byte");
        assert(m.textOf(*m.find(0x0280)) == nullptr && "a cc65 map carries no text");
        std::printf("[1] cc65: any order, several spans, two segments, a quoted comma\n");
    }

    // ---- 2: who wins --------------------------------------------------------------
    {
        const std::string dbg =
            "version\tmajor=2,minor=0\n"
            "file\tid=0,name=\"main.c\"\n"
            "file\tid=1,name=\"main.s\"\n"
            "file\tid=2,name=\"macros.inc\"\n"
            "seg\tid=0,name=\"CODE\",start=0x0300\n"
            "span\tid=0,seg=0,start=0,size=6\n"
            "span\tid=1,seg=0,start=0,size=2\n"
            "span\tid=2,seg=0,start=2,size=2\n"
            "line\tid=0,file=2,line=3,type=2,span=1\n"      // a macro body
            "line\tid=1,file=1,line=20,span=1\n"            // the assembly line
            "line\tid=2,file=0,line=7,type=1,span=0\n"      // the C statement
            "line\tid=3,file=1,line=21,span=2\n"
            "line\tid=4,file=1,line=99,span=2\n"            // same rank, later: loses
            "line\tid=5,file=2,line=4,type=2,span=2\n";
        sm::Map m;
        assert(sm::parseCc65Dbg(dbg, m));
        assert(m.find(0x0300)->file == 0 && m.find(0x0300)->line == 7 && "C wins over assembly and macro");
        assert(m.find(0x0302)->file == 1 && m.find(0x0302)->line == 21 && "assembly over a macro, the first of two");
        std::printf("[2] an address claimed twice: C, then assembly, then a macro body\n");
    }

    // ---- 3: ACME ------------------------------------------------------------------
    {
        const std::string rep =
            "\n; ******** Source: demo.a\n"
            "     1                          ; a demo\n"
            "     2                          \t*= $0800\n"
            "     3  0800 a900               START\tlda #$00\n"
            "     4  0802 8d00048d01048d02...\t+fill3\n"
            "     5                          !source \"sub.a\"\n"
            "\n; ******** Source: sub.a\n"
            "     1  080b 60                 sub\trts\n"
            "\n; ******** Source: demo.a\n"
            "     6  080c 4c0008             \tjmp START\n";
        sm::Map m;
        assert(sm::parseAcmeReport(rep, m) && m.error.empty());
        assert(m.files.size() == 2 && m.files[0] == "demo.a" && m.files[1] == "sub.a");
        assert(m.at.size() == 4 && !m.find(0x0801));
        assert(m.find(0x0800)->file == 0 && m.find(0x0800)->line == 3);
        assert(m.find(0x0802)->line == 4 && "a row cut with ... still starts where it says");
        assert(m.find(0x080B)->file == 1 && m.find(0x080B)->line == 1 && "the included file");
        assert(m.find(0x080C)->file == 0 && m.find(0x080C)->line == 6 && "and back in the parent");
        // The report carries the text, TABs and all, from column 32.
        assert(*m.textOf(*m.find(0x0800)) == "START\tlda #$00");
        assert(*m.textOf(*m.find(0x0802)) == "\t+fill3");
        assert(*m.textOf(*m.find(0x080B)) == "sub\trts");
        assert(m.text[0].size() == 6 && m.text[0][0] == "; a demo" && m.text[0][1] == "\t*= $0800");
        sm::Line beyond{0, 7, 0};
        assert(m.textOf(beyond) == nullptr && m.textOf(sm::Line{5, 1, 0}) == nullptr && m.textOf(sm::Line{0, 0, 0}) == nullptr);
        // No banner at all (a single file, an older ACME): still a map.
        sm::Map bare;
        assert(sm::parseAcmeReport("     1  c000 ea                 \tnop\n", bare) && bare.find(0xC000) &&
               bare.files.size() == 1);
        std::printf("[3] ACME: columns, silent rows, an include and back, the text\n");
    }

    // ---- 4: sniffing, refusals -------------------------------------------------------
    {
        assert(sm::sniff("version\tmajor=2,minor=0\nfile\tid=0\n") == sm::Kind::Cc65Dbg);
        assert(sm::sniff("\n; ******** Source: a.a\n     1  0800 ea                 nop\n") == sm::Kind::AcmeReport);
        assert(sm::sniff("     1  0800 ea                 nop\n") == sm::Kind::AcmeReport);
        assert(sm::sniff("0300: A9 00 8D 12 D0\n") == sm::Kind::Unknown && "a Monitor dump is neither");
        assert(sm::sniff("") == sm::Kind::Unknown && sm::sniff("al 00FFEF .ECHO\n") == sm::Kind::Unknown);
        sm::Map m;
        assert(!sm::parse("hello\n", m) && !m.error.empty() && m.empty());
        assert(!sm::parseCc65Dbg("file\tid=0,name=\"x.s\"\n", m) && m.error.find("version") != std::string::npos);
        assert(!sm::parseCc65Dbg("version\tmajor=2,minor=0\nfile\tid=0,name=\"x.s\"\n", m) &&
               m.error.find("-g") != std::string::npos && "no line record: say what is missing");
        assert(!sm::parseAcmeReport("     1                          ; nothing assembled\n", m));
        // Damaged numbers are skipped, never read as zero: an address past 64 KB,
        // a span that does not exist, a line 0.
        const std::string damaged =
            "version\tmajor=2,minor=0\nfile\tid=0,name=\"x.s\"\nseg\tid=0,start=0xFFF0\n"
            "span\tid=0,seg=0,start=32,size=1\nspan\tid=1,seg=0,start=1,size=1\nspan\tid=2,seg=9,start=0,size=1\n"
            "line\tid=0,file=0,line=1,span=0\nline\tid=1,file=0,line=2,span=7\nline\tid=2,file=0,line=0,span=1\n"
            "line\tid=3,file=0,line=3,span=2\nline\tid=4,file=0,line=4,span=1\nline\tid=5,file=3,line=5,span=1\n"
            "line\tid=6,file=0,line=x,span=1\n";
        assert(sm::parseCc65Dbg(damaged, m) && m.at.size() == 1 && m.find(0xFFF1)->line == 4);
        assert(sm::parse("version\tmajor=2,minor=0\r\nfile\tid=0,name=\"x.s\"\r\nseg\tid=0,start=0x0300\r\n"
                         "span\tid=0,seg=0,start=0,size=1\r\nline\tid=0,file=0,line=1,span=0\r\n", m) &&
               m.files[0] == "x.s" && "CRLF");
        std::printf("[4] told apart by content; damaged records skipped, not read as zero\n");
    }

    // ---- 5: text ------------------------------------------------------------------
    {
        sm::Map m;
        assert(sm::parse("version\tmajor=2,minor=0\nfile\tid=0,name=\"x.s\"\nseg\tid=0,start=0x0300\n"
                         "span\tid=0,seg=0,start=0,size=1\nline\tid=0,file=0,line=2,span=0\n", m));
        sm::setText(m, 0, "; first\r\nstart:\tlda #1\n\n");
        assert(m.text[0].size() == 3 && *m.textOf(*m.find(0x0300)) == "start:\tlda #1");
        sm::setText(m, 5, "ignored");
        sm::setText(m, -1, "ignored");
        assert(sm::shown("start:\tlda #1", 40) == "start:  lda #1" && "a TAB opens to the next column of 8");
        assert(sm::shown("\t\tx", 40) == "                x");
        assert(sm::shown("abcdefghij", 4) == "abcd" && sm::shown("", 10).empty());
        assert(sm::shown(std::string("a\x01" "b\x7F" "c"), 10) == "a?b?c" && "nothing unprintable reaches the listing");
        assert(sm::shown("\t\t\t\t\t\t", 20).size() == 20);
        std::printf("[5] the source text, and a line as the listing shows it\n");
    }
    return 0;
}
