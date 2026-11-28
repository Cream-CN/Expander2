//============================================================================
// ExpanderCLI —— Expander 记号层的命令行前端（2026-11 重建）
//
// 设计约束（与 GUI 保持单一事实来源）：
//   · 记号列表、展开、定义文本全部来自 Header/notation/registry.hpp 的注册中心，
//     本文件不维护任何重复的记号表；
//   · 每个记号只有一种展开（“保留末项”），命令层面不做额外截断；
//   · 纯文本进出，便于脚本与差分工具调用（可直接做跨实现的逐字节比对）；
//   · 交互式界面不在此实现，交给 GUI。
//
// 命令：
//   list     列出全部记号
//   expand   一步展开
//   chain    连续展开直到不再变化 / 达到步数上限
//   show-def 打印记号定义文本
//   translate 互译器（0-Y ⇄ BMS 等）
//   version  版本信息
//============================================================================

#include <charconv>
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "Definitions.h"                      // expander_defs::lookup
#include "Header/notation/registry.hpp"       // 注册中心：全部记号 + 统一接口
#include "Header/notation/translator.hpp"     // 互译器契约
#include "Header/notation/translator_0y_bms.hpp"

namespace cli {

using omegay::notation::ExpandResult;
using omegay::notation::INotation;
using omegay::notation::NotationRegistry;
using omegay::notation::registered_notations;

inline constexpr const char* kProgramName = "ExpanderCLI";
inline constexpr const char* kVersion = "1.2.0";

//--------------------------------------------------------------------------
// 控制台：统一用 UTF-8 输出，避免中文记号名在代码页 936 下变成问号。
//--------------------------------------------------------------------------
void setupConsole() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

//--------------------------------------------------------------------------
// 注册中心访问。registered_notations() 首次调用会完成注册（懒初始化）。
//--------------------------------------------------------------------------
const std::vector<std::unique_ptr<INotation>>& allNotations() {
    return registered_notations();
}

const INotation* findNotation(std::string_view id) {
    (void)allNotations();
    return NotationRegistry::instance().by_id(id);
}

std::string_view kindOf(const INotation& n) {
    if (n.has_text_n()) return "text/param";
    if (n.has_text()) return "text";
    return "sequence";
}

bool parseInt(std::string_view s, int& out) {
    if (s.empty()) return false;
    auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

//--------------------------------------------------------------------------
// 用法与帮助
//--------------------------------------------------------------------------
void printUsage() {
    std::cout << "用法:\n"
              << "  " << kProgramName << " list\n"
              << "  " << kProgramName << " expand   <id> \"<文本>\" <项数> [参数]\n"
              << "  " << kProgramName << " chain    <id> \"<文本>\" <项数> [参数] [最大步数=100]\n"
              << "  " << kProgramName << " show-def <id>\n"
              << "  " << kProgramName << " translate [<互译器id> \"<表达式>\"]\n"
              << "  " << kProgramName << " version\n";
}

void printHelp() {
    std::cout << kProgramName << " " << kVersion
              << " —— Expander 记号层命令行版\n\n";
    printUsage();
    std::cout << "\n命令:\n"
              << "  list       列出全部记号（id、显示名、类型）。\n"
              << "  expand     一步展开，输出即该记号的“保留末项”展开结果。\n"
              << "  chain      反复展开，直到文本不再变化或达到最大步数。\n"
              << "  show-def   打印记号的统一定义文本。\n"
              << "  translate  把一种记号的表达式互译为另一种记号的表达式。\n"
              << "  version    显示版本。\n"
              << "\n说明:\n"
              << "  - 文本含空格时用双引号括起。\n"
              << "  - 序列型记号填逗号分隔序列；文本型/参数化记号填记号自身文本。\n"
              << "  - <项数> 必须为正整数；参数化记号缺省使用默认参数。\n";
}

//--------------------------------------------------------------------------
// list
//--------------------------------------------------------------------------
int runList() {
    const auto& table = allNotations();
    std::cout << "共 " << table.size() << " 个记号:\n";
    for (const auto& p : table) {
        const auto& meta = p->meta();
        std::cout << "  " << meta.id << "  \t" << meta.display_name
                  << "  [" << kindOf(*p) << "]";
        if (p->has_text_n()) {
            std::cout << "  (参数 " << meta.param_min << "-" << meta.param_max
                      << ", 默认 " << meta.param_default << ")";
        }
        std::cout << "\n";
    }
    return 0;
}

//--------------------------------------------------------------------------
// expand / chain 共用的参数解析
//--------------------------------------------------------------------------
struct ExpandArgs {
    const INotation* notation = nullptr;
    std::string text;
    int term = 0;
    int param = 0;
};

// 解析 a[1..4]，失败时已打印原因并返回 false。
bool parseExpandArgs(const std::vector<std::string>& a, ExpandArgs& out) {
    out.notation = findNotation(a[1]);
    if (!out.notation) {
        std::cout << "未知记号 id: " << a[1] << "（用 list 查看）\n";
        return false;
    }
    out.text = a[2];
    if (!parseInt(a[3], out.term)) {
        std::cout << "项数必须是整数\n";
        return false;
    }
    if (out.term < 1) {
        std::cout << "项数必须为正整数\n";
        return false;
    }
    const auto& meta = out.notation->meta();
    out.param = meta.param_default;
    if (out.notation->has_text_n() && a.size() >= 5) {
        if (!parseInt(a[4], out.param)) {
            std::cout << "参数必须是整数\n";
            return false;
        }
    }
    if (out.text.empty()) {
        std::cout << "序列不能为空\n";
        return false;
    }
    return true;
}

int runExpand(const std::vector<std::string>& a) {
    if (a.size() < 4) {
        std::cout << "用法: " << kProgramName
                  << " expand <id> \"<文本>\" <项数> [参数]\n";
        return 2;
    }
    ExpandArgs p;
    if (!parseExpandArgs(a, p)) return 2;

    ExpandResult r = p.notation->expand(p.text, p.term, p.param);
    if (!r.ok) {
        std::cout << r.err << "\n";
        return 2;
    }
    std::cout << r.text << "\n";
    return 0;
}

int runChain(const std::vector<std::string>& a) {
    if (a.size() < 4) {
        std::cout << "用法: " << kProgramName
                  << " chain <id> \"<文本>\" <项数> [参数] [最大步数]\n";
        return 2;
    }
    ExpandArgs p;
    if (!parseExpandArgs(a, p)) return 2;

    int maxSteps = 100;
    if (a.size() >= 6) {
        if (!parseInt(a[5], maxSteps)) {
            std::cout << "最大步数必须是整数\n";
            return 2;
        }
        if (maxSteps < 1) maxSteps = 1;
    }

    std::string text = p.text;
    std::cout << "步骤 0: " << text << "\n";
    for (int step = 1; step <= maxSteps; ++step) {
        ExpandResult r = p.notation->expand(text, p.term, p.param);
        if (!r.ok) {
            std::cout << "（第 " << step << " 步出错）" << r.err << "\n";
            return 0;
        }
        std::cout << "步骤 " << step << ": " << r.text << "\n";
        if (r.text == text) {
            std::cout << "结果不再变化，停止。\n";
            return 0;
        }
        if (r.text.empty() || r.text == "[]") {
            std::cout << "已达最小（空序列），停止。\n";
            return 0;
        }
        text = std::move(r.text);
    }
    std::cout << "达到最大步数 " << maxSteps << "，停止。\n";
    return 0;
}

int runShowDef(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::cout << "用法: " << kProgramName << " show-def <id>\n";
        return 2;
    }
    const INotation* n = findNotation(a[1]);
    if (!n) {
        std::cout << "未知记号 id: " << a[1] << "（用 list 查看）\n";
        return 2;
    }
    std::string_view def = expander_defs::lookup(n->definition_resource_id());
    if (def.empty()) {
        std::cout << "（该记号暂无定义文本）\n";
        return 0;
    }
    std::cout << def << "\n";
    return 0;
}

//--------------------------------------------------------------------------
// translate：互译器表（方向性：A→B 与 B→A 是两条独立条目）
//--------------------------------------------------------------------------
struct TranslatorEntry {
    const char* id;
    const char* display_name;
    const char* source;
    const char* target;
    const char* description;
    omegay::translator::TranslateFn translate;
};

const TranslatorEntry kTranslators[] = {
    { "identity", "恒等互译器", "任意", "相同（不改变）",
      "占位互译器：把输入原样返回，作为互译器框架的基线。",
      &omegay::translator::identityTranslate },
    { "0y-to-bms", "0-Y → BMS", "0-Y 序列", "BMS 矩阵",
      "用山脉图把 0-Y 序列互译为等价 BMS 矩阵文本。",
      &omegay::translator::zeroYToBmsTranslate },
    { "bms-to-0y", "BMS → 0-Y", "BMS 矩阵", "0-Y 序列",
      "反用山脉图，把 BMS 矩阵文本互译为等价 0-Y 序列。",
      &omegay::translator::bmsToZeroYTranslate },
};

const TranslatorEntry* findTranslator(std::string_view id) {
    for (const TranslatorEntry& t : kTranslators)
        if (id == t.id) return &t;
    return nullptr;
}

int runTranslate(const std::vector<std::string>& a) {
    if (a.size() < 2) {   // 无参数：列出全部互译器
        std::cout << "互译器（Translator）：把一种记号的合法表达式互译为表示同一序数的"
                     "另一种记号的表达式。\n\n共 "
                  << (sizeof(kTranslators) / sizeof(kTranslators[0])) << " 个互译器:\n";
        for (const TranslatorEntry& t : kTranslators) {
            std::cout << "  " << t.id << "  " << t.display_name
                      << "（" << t.source << " → " << t.target << "）\n"
                      << "      " << t.description << "\n";
        }
        std::cout << "\n用法: " << kProgramName << " translate <互译器id> \"<表达式>\"\n";
        return 0;
    }

    const TranslatorEntry* t = findTranslator(a[1]);
    if (!t) {
        std::cout << "未知互译器 id: " << a[1] << "（不带参数运行 translate 可查看列表）\n";
        return 2;
    }
    if (a.size() < 3) {
        std::cout << "用法: " << kProgramName << " translate " << a[1] << " \"<表达式>\"\n";
        return 2;
    }

    std::string out = t->translate(a[2]);
    if (out.starts_with("互译失败")) {   // 失败文本不是有效表达式
        std::cout << out << "\n";
        return 2;
    }
    std::cout << out << "\n";
    return 0;
}

} // namespace cli

int main(int argc, char** argv) {
    cli::setupConsole();

    // 只保留 argv[1..]：a[0] 为命令名，a[1] 起为参数（与各命令的参数下标约定一致）。
    std::vector<std::string> a;
    a.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) a.emplace_back(argv[i] == nullptr ? "" : argv[i]);

    if (a.empty()) {
        cli::printUsage();
        return 2;
    }

    const std::string& cmd = a[0];
    if (cmd == "list") return cli::runList();
    if (cmd == "expand") return cli::runExpand(a);
    if (cmd == "chain") return cli::runChain(a);
    if (cmd == "show-def") return cli::runShowDef(a);
    if (cmd == "translate") return cli::runTranslate(a);
    if (cmd == "help" || cmd == "--help" || cmd == "-h") { cli::printHelp(); return 0; }
    if (cmd == "version" || cmd == "--version" || cmd == "-v") {
        std::cout << cli::kProgramName << " " << cli::kVersion << "\n";
        return 0;
    }

    std::cout << "未知命令: " << cmd << "\n\n";
    cli::printUsage();
    return 2;
}
