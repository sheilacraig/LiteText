# 批量清洗会同时记录删除和插入。撤销栈按块存储，避免扩容时在界面线程复制全部历史。
# 单次动作的正文始终连续，保持 Scintilla 返回的指针和动作长度契约。
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${SCINTILLA_DIR}/src/UndoHistory.h" "${SCINTILLA_DIR}/src/UndoHistory.cxx")
file(READ "${SCINTILLA_DIR}/src/UndoHistory.h" header)
_litetext_scintilla_replace(header "std::string stack;" [=[
struct Block {
		size_t start;
		std::string bytes;
	};
	std::vector<Block> blocks;]=])
_litetext_scintilla_replace(header "CurrentText() const" "CurrentText(size_t before=0) const")
file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/UndoHistory.h" CONTENT "${header}" @ONLY)

file(READ "${SCINTILLA_DIR}/src/UndoHistory.cxx" content)
_litetext_scintilla_replace(content "stack.clear();" "blocks.clear();")
_litetext_scintilla_replace_range(content "if (current < stack.length())" "void ScrapStack::SetCurrent(" [=[
constexpr size_t limit = 1024 * 1024;
	// 撤销后发生新编辑，截掉重做分支，保留当前动作之前的字节。
	while (!blocks.empty() && blocks.back().start >= current)
		blocks.pop_back();
	if (!blocks.empty())
		blocks.back().bytes.resize(current - blocks.back().start);
	if (blocks.empty() || blocks.back().bytes.size() + length > limit)
		blocks.push_back({current, {}});
	auto &bytes = blocks.back().bytes;
	bytes.append(text, length);
	current += length;
	return bytes.data() + bytes.size() - length;
}

]=])
_litetext_scintilla_replace(content "if ((current + length) <= stack.length())"
    "if (!blocks.empty() && current + length <= blocks.back().start + blocks.back().bytes.size())")
_litetext_scintilla_replace(content "ScrapStack::CurrentText() const" "ScrapStack::CurrentText(size_t before) const")
_litetext_scintilla_replace(content "return stack.data() + current;" "return TextAt(current - before);")
_litetext_scintilla_replace(content "return stack.data() + position;" [=[
if (blocks.empty()) return "";
	const auto next = std::upper_bound(blocks.begin(), blocks.end(), position,
		[](size_t at, const Block &block) { return at < block.start; });
	const auto &block = *(next - 1);
	return block.bytes.data() + (position - block.start);]=])
_litetext_scintilla_replace(content "scraps->CurrentText() - acta.lenData" "scraps->CurrentText(acta.lenData)")
file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/UndoHistory.cxx" CONTENT "${content}" @ONLY)
