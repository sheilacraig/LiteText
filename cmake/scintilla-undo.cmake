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
_litetext_scintilla_replace(header "CurrentText() const" "CurrentText(size_t before=0, size_t length=0) const")
_litetext_scintilla_replace(header "TextAt(size_t position)" "TextAt(size_t position, size_t length=0)")
file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/UndoHistory.h" CONTENT "@header@" @ONLY)

file(READ "${SCINTILLA_DIR}/src/UndoHistory.cxx" content)
_litetext_scintilla_replace(content "stack.clear();" "blocks.clear();")
_litetext_scintilla_replace(content "const size_t lengthSum = actions.LengthTo(action);" [=[
if (action < 0 || action > actions.SSize())
		throw std::out_of_range("撤销动作编号无效");
	const size_t lengthSum = actions.LengthTo(action);]=])
_litetext_scintilla_replace_range(content "if (current < stack.length())" "void ScrapStack::SetCurrent(" [=[
constexpr size_t limit = 1024 * 1024;
	if (!length) return TextAt(current);
	if (length > SIZE_MAX - current) throw std::length_error("撤销文本过长");
	size_t keep = blocks.size();
	while (keep && blocks[keep-1].start >= current) --keep;
	const size_t offset = keep ? current - blocks[keep-1].start : 0;
	if ((!keep && current) || (keep && offset > blocks[keep-1].bytes.size()))
		throw std::out_of_range("撤销文本位置无效");
	// 先完成可能失败的内存分配，再截断重做分支。replace 失败时原字符串不变。
	if (keep && length <= limit && offset <= limit - length) {
		blocks[keep-1].bytes.replace(offset, std::string::npos, text, length);
		blocks.resize(keep);
	} else {
		Block added{current, std::string(text, length)};
		if (keep == blocks.size()) {
			blocks.push_back(std::move(added));
		} else {
			blocks[keep] = std::move(added);
			blocks.resize(keep + 1);
		}
		if (keep) blocks[keep-1].bytes.resize(offset);
	}
	current += length;
	const auto &bytes = blocks.back().bytes;
	return bytes.data() + bytes.size() - length;
}

]=])
_litetext_scintilla_replace(content "if ((current + length) <= stack.length())"
    "if (!blocks.empty() && length <= SIZE_MAX - current && current + length <= blocks.back().start + blocks.back().bytes.size())")
_litetext_scintilla_replace(content "ScrapStack::CurrentText() const" "ScrapStack::CurrentText(size_t before, size_t length) const")
_litetext_scintilla_replace(content "return stack.data() + current;" "return before <= current ? TextAt(current - before, length) : nullptr;")
_litetext_scintilla_replace(content "ScrapStack::TextAt(size_t position)" "ScrapStack::TextAt(size_t position, size_t length)")
_litetext_scintilla_replace(content "return stack.data() + position;" [=[
if (blocks.empty()) return position || length ? nullptr : "";
	const auto next = std::upper_bound(blocks.begin(), blocks.end(), position,
		[](size_t at, const Block &block) { return at < block.start; });
	if (next == blocks.begin()) return nullptr;
	const auto &block = *(next - 1);
	const size_t offset = position - block.start;
	if (offset > block.bytes.size() || length > block.bytes.size() - offset) return nullptr;
	return block.bytes.data() + offset;]=])
_litetext_scintilla_replace(content "scraps->TextAt(position);" "scraps->TextAt(position, length);
	if (!scrap) return {};")
_litetext_scintilla_replace(content "scraps->CurrentText() - acta.lenData;" "scraps->CurrentText(acta.lenData, acta.lenData);
		if (!acta.data) acta.lenData = 0;")
_litetext_scintilla_replace(content "scraps->CurrentText();" "scraps->CurrentText(0, acta.lenData);
		if (!acta.data) acta.lenData = 0;")
# 先在末尾准备动作元数据，确保写入正文成功后覆盖重做分支无需再分配内存。
_litetext_scintilla_replace_range(content "const char *dataNew = lengthData ? scraps->Push(" "void UndoHistory::BeginUndoAction(" [=[
const auto count = actions.SSize();
	const char *dataNew = nullptr;
	try {
		actions.PushBack();
		actions.Create(count, at, position, lengthData, mayCoalesce);
		if (lengthData) dataNew = scraps->Push(data, lengthData);
	} catch (...) {
		actions.Truncate(count);
		throw;
	}
	if (currentAction < count) {
		actions.Create(currentAction, at, position, lengthData, mayCoalesce);
		actions.Truncate(currentAction+1);
	}
	currentAction++;
	return dataNew;
}

]=])
_litetext_scintilla_replace(content "scraps->Push(text, length);" [=[
try {
		scraps->Push(text, length);
	} catch (...) {
		actions.lengths.ClearValueAt(actions.SSize()-1);
		throw;
	}]=])
file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/UndoHistory.cxx" CONTENT "@content@" @ONLY)
