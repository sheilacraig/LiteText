# 在原生源文件列表定义后、创建 scintilla_qt 前引入。只生成构建目录副本，不改 third_party。
# SCINTILLA_CORE_SOURCES 会重定向到副本；调用方须把 SCINTILLA_LONG_LINE_CORE_DIR
# 放在 scintilla_qt 的 PUBLIC 包含目录首位，确保所有使用者采用同一份内部类布局。
include_guard(DIRECTORY)

if(NOT DEFINED SCINTILLA_CORE_SOURCES OR NOT DEFINED SCINTILLA_QT_SOURCES)
    message(FATAL_ERROR "请在 Scintilla 原生及 Qt 源文件列表定义后引入长行适配")
endif()

function(_litetext_scintilla_replace variable before after)
    string(FIND "${${variable}}" "${before}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Scintilla 长行适配锚点已变化，请检查：${before}")
    endif()
    string(REPLACE "${before}" "${after}" changed "${${variable}}")
    set(${variable} "${changed}" PARENT_SCOPE)
endfunction()

function(_litetext_scintilla_replace_range variable first following replacement)
    string(FIND "${${variable}}" "${first}" start)
    string(FIND "${${variable}}" "${following}" end)
    if(start EQUAL -1 OR end EQUAL -1 OR end LESS_EQUAL start)
        message(FATAL_ERROR "Scintilla 长行适配函数边界已变化：${first}")
    endif()
    math(EXPR length "${end} - ${start}")
    string(SUBSTRING "${${variable}}" ${start} ${length} original)
    _litetext_scintilla_replace(${variable} "${original}" "${replacement}")
    set(${variable} "${${variable}}" PARENT_SCOPE)
endfunction()

set(SCINTILLA_LONG_LINE_CORE_DIR "${CMAKE_CURRENT_BINARY_DIR}/scintilla-long-lines")
file(MAKE_DIRECTORY "${SCINTILLA_LONG_LINE_CORE_DIR}")
file(GLOB _litetext_scintilla_headers CONFIGURE_DEPENDS "${SCINTILLA_DIR}/src/*.h")
foreach(header IN LISTS _litetext_scintilla_headers)
    get_filename_component(name "${header}" NAME)
    # 纯文本不预留逐字节样式。首次启用词法器时，直接为现有正文补齐样式，不重建文档或撤销栈。
    if(name STREQUAL "CellBuffer.h" OR name STREQUAL "Document.h")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${header}")
        file(READ "${header}" body)
        if(name STREQUAL "CellBuffer.h")
            _litetext_scintilla_replace(body "[[nodiscard]] bool HasStyles() const noexcept;" [=[
[[nodiscard]] bool HasStyles() const noexcept;
	void EnableStyles() {
		if (!hasStyles) {
			style.InsertValue(0, substance.Length(), 0);
			hasStyles = true;
		}
	}]=])
        else()
            _litetext_scintilla_replace(body "bool CanUndo() const noexcept { return cb.CanUndo(); }"
                "bool CanUndo() const noexcept { return cb.CanUndo(); }\n\tvoid EnableStyles() { cb.EnableStyles(); }\n\tSci::Line displayLineOffset = 0;")
        endif()
        file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}" CONTENT "@body@" @ONLY)
        continue()
    endif()
    if(name STREQUAL "PositionCache.h" OR name STREQUAL "UndoHistory.h")
        continue()
    endif()
    configure_file("${header}" "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}" COPYONLY)
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/scintilla-undo.cmake")
file(READ "${SCINTILLA_DIR}/src/PositionCache.h" _litetext_position_header)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${SCINTILLA_DIR}/src/PositionCache.h" "${SCINTILLA_DIR}/src/PositionCache.cxx"
    "${SCINTILLA_DIR}/src/EditView.cxx")
_litetext_scintilla_replace(_litetext_position_header
    "\tsize_t EntryForLine(Sci::Line line) const noexcept;\n" "")
_litetext_scintilla_replace(_litetext_position_header
    "\tstd::unique_ptr<XWidth[]> positions;"
    "\tstd::unique_ptr<XWidth[]> positions;\n\tsize_t positionCapacity = 0;\n\tbool uniformPositions = false;")
_litetext_scintilla_replace(_litetext_position_header
    "\t[[nodiscard]] XYPOSITION GetPosition(Sci::Position index) const noexcept;"
    [=[
	void SetUniformPositions(XYPOSITION width) noexcept;
	[[nodiscard]] bool HasUniformPositions() const noexcept { return uniformPositions; }
	Sci::Position uniformIndentEnd = 0;
	[[nodiscard]] XYPOSITION UniformPositionWidth() const noexcept { return characterWidthMean; }
	[[nodiscard]] size_t PositionMemoryBytes() const noexcept { return positions ? positionCapacity * sizeof(XWidth) : 0; }
	[[nodiscard]] XYPOSITION GetPosition(Sci::Position index) const noexcept;]=])
_litetext_scintilla_replace(_litetext_position_header
    "\tvoid ClearPositions();" "\tvoid ClearPositions();\n\t[[nodiscard]] size_t MemoryBytes() const noexcept;")
_litetext_scintilla_replace(_litetext_position_header
    "\tstd::vector<std::shared_ptr<LineLayout>>cache;"
    "\tstd::vector<std::shared_ptr<LineLayout>>cache;\n\tstd::vector<uint64_t> cacheAges;\n\tuint64_t cacheClock = 0;\n\tSci::Line cachedDocumentLines = 0;")
_litetext_scintilla_replace(_litetext_position_header
    "\tScintilla::LineCache GetLevel() const noexcept { return level; }"
    [=[
	Scintilla::LineCache GetLevel() const noexcept { return level; }
	static constexpr size_t byteBudget = size_t{256} * 1024 * 1024;
	static constexpr size_t entryLimit = 256;
	[[nodiscard]] size_t MemoryBytes() const noexcept;
	void TrimToBudget(const LineLayout *keep, size_t reserveBytes = 0) noexcept;]=])
include("${CMAKE_CURRENT_LIST_DIR}/scintilla-window.cmake")
_litetext_window_header(_litetext_position_header)
file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/PositionCache.h"
    CONTENT "@_litetext_position_header@" @ONLY)

# 从主适配已经生成的源文件继续处理，保留其字形片段缓存长度等既有修复。
set(_litetext_new_core_sources)
foreach(source IN LISTS SCINTILLA_CORE_SOURCES)
    get_filename_component(name "${source}" NAME)
    list(APPEND _litetext_new_core_sources "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}")
    # 分段文档只改变边栏绘制的行号，控件内部的行坐标仍为局部坐标。
    if(name STREQUAL "MarginView.cxx")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
        file(READ "${source}" content)
        _litetext_scintilla_replace(content "sNumber = std::to_string(lineDoc + 1);"
            "if (model.pdoc->displayLineOffset >= 0) sNumber = std::to_string(model.pdoc->displayLineOffset + lineDoc + 1);")
        file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}" CONTENT "@content@" @ONLY)
        continue()
    endif()
    if(name STREQUAL "UndoHistory.cxx")
        continue()
    endif()
    if(NOT name STREQUAL "PositionCache.cxx" AND NOT name STREQUAL "EditView.cxx")
        configure_file("${source}" "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}" COPYONLY)
        continue()
    endif()
    file(READ "${source}" content)
    if(name STREQUAL "PositionCache.cxx")
        _litetext_scintilla_replace_range(content "constexpr size_t AlignUp(" "constexpr bool GraphicASCII(" "")
        _litetext_scintilla_replace(content
            "\tpositions = std::make_unique<XWidth[]>(size);"
            [=[
	// 先记录容量；只有通用排版路径实际需要逐字节位置数组时才分配。
	positions.reset();
	positionCapacity = size;
	uniformPositions = false;]=])
        _litetext_scintilla_replace(content
            "\tstd::fill(&positions[0], &positions[size], 0.0f);"
            [=[
	uniformPositions = false;
	if (!positions) positions = std::make_unique<XWidth[]>(positionCapacity);
	std::fill(&positions[0], &positions[size], 0.0f);]=])
        _litetext_scintilla_replace(content
            "\treturn positions[index] + (characterWidthMean * static_cast<XYPOSITION>(index));"
            "\treturn (uniformPositions ? 0.0 : positions[index]) + (characterWidthMean * static_cast<XYPOSITION>(index));")
        _litetext_scintilla_replace(content
            "XYPOSITION XPositions::GetWidth(Sci::Position end, Sci::Position start) const noexcept {"
            [=[
void XPositions::SetUniformPositions(XYPOSITION width) noexcept {
	positions.reset();
	uniformPositions = true;
	characterWidthMean = width;
}

XYPOSITION XPositions::GetWidth(Sci::Position end, Sci::Position start) const noexcept {]=])
        _litetext_scintilla_replace(content
            "void LineLayout::Invalidate(ValidLevel validity_) noexcept {"
            [=[
size_t LineLayout::MemoryBytes() const noexcept {
	const size_t capacity = static_cast<size_t>(maxLineLength) + 1;
	size_t bytes = sizeof(*this) + capacity * (sizeof(char) + sizeof(unsigned char)) +
		PositionMemoryBytes() + static_cast<size_t>(lenLineStarts) * sizeof(int);
	if (bidiData) {
		bytes += sizeof(BidiData) + bidiData->stylesFonts.capacity() * sizeof(std::shared_ptr<Font>) +
			bidiData->widthReprs.capacity() * sizeof(XYPOSITION);
	}
	return bytes;
}

void LineLayout::Invalidate(ValidLevel validity_) noexcept {]=])

        _litetext_scintilla_replace_range(content
            "size_t LineLayoutCache::EntryForLine("
            "void LineLayoutCache::Deallocate()"
            [=[
void LineLayoutCache::AllocateForLevel(Sci::Line /*linesOnScreen*/, Sci::Line linesInDoc) {
	// 页面和文档共用有界 LRU，增删换行不改变槽位、访问时钟和样式失效状态。
	size_t entries = 0;
	if (level == LineCache::Caret) entries = 1;
	else if (level == LineCache::Page || level == LineCache::Document) entries = entryLimit;
	if (entries != cache.size()) {
		cache.resize(entries);
		cacheAges.resize(entries, 0);
	}
	if (level == LineCache::Page || level == LineCache::Document) {
		if (linesInDoc < cachedDocumentLines) {
			for (size_t i = 0; i < cache.size(); ++i) {
				if (cache[i] && cache[i]->LineNumber() >= linesInDoc) {
					cache[i].reset();
					cacheAges[i] = 0;
				}
			}
		}
		cachedDocumentLines = linesInDoc;
	}
}

]=])
        _litetext_scintilla_replace(content
            [=[
void LineLayoutCache::Deallocate() noexcept {
	maxValidity = LineLayout::ValidLevel::invalid;
	cache.clear();
}]=]
            [=[
void LineLayoutCache::Deallocate() noexcept {
	maxValidity = LineLayout::ValidLevel::invalid;
	cache.clear();
	cacheAges.clear();
	cacheClock = 0;
	cachedDocumentLines = 0;
}]=])
        _litetext_scintilla_replace(content
            "\t\tmaxValidity = LineLayout::ValidLevel::invalid;\n\t\tcache.clear();"
            "\t\tDeallocate();")
        _litetext_scintilla_replace_range(content
            "std::shared_ptr<LineLayout> LineLayoutCache::Retrieve("
            "namespace {\n\n// Simply pack"
            [=[
size_t LineLayoutCache::MemoryBytes() const noexcept {
	size_t bytes = sizeof(*this) + cache.capacity() * sizeof(std::shared_ptr<LineLayout>) +
		cacheAges.capacity() * sizeof(uint64_t);
	for (const auto &layout : cache) if (layout) bytes += layout->MemoryBytes();
	return bytes;
}

void LineLayoutCache::TrimToBudget(const LineLayout *keep, size_t reserveBytes) noexcept {
	size_t used = MemoryBytes();
	while (used > byteBudget || reserveBytes > byteBudget - used) {
		size_t oldest = cache.size();
		for (size_t i = 0; i < cache.size(); ++i) {
			if (cache[i] && cache[i].get() != keep &&
				(oldest == cache.size() || cacheAges[i] < cacheAges[oldest])) oldest = i;
		}
		// 原生单行本身超过预算时保留当前项；其余缓存已全部清退。
		if (oldest == cache.size()) break;
		used -= cache[oldest]->MemoryBytes();
		cache[oldest].reset();
		cacheAges[oldest] = 0;
	}
}

std::shared_ptr<LineLayout> LineLayoutCache::Retrieve(Sci::Line lineNumber, Sci::Line /*lineCaret*/, int maxChars, int styleClock_,
                                      Sci::Line linesOnScreen, Sci::Line linesInDoc) {
	AllocateForLevel(linesOnScreen, linesInDoc);
	if (styleClock != styleClock_) {
		Invalidate(LineLayout::ValidLevel::checkTextAndStyle);
		styleClock = styleClock_;
	}
	maxValidity = LineLayout::ValidLevel::lines;
	if (cache.empty()) return std::make_shared<LineLayout>(lineNumber, maxChars);
	if (++cacheClock == 0) {
		std::fill(cacheAges.begin(), cacheAges.end(), 0);
		cacheClock = 1;
	}
	for (size_t i = 0; i < cache.size(); ++i) {
		if (!cache[i] || cache[i]->LineNumber() != lineNumber) continue;
		if (cache[i]->CanHold(lineNumber, maxChars)) {
			cacheAges[i] = cacheClock;
			return cache[i];
		}
		cache[i].reset();
		cacheAges[i] = 0;
	}
	size_t slot = cache.size();
	for (size_t i = 0; i < cache.size(); ++i) {
		if (!cache[i]) { slot = i; break; }
	}
	if (slot == cache.size()) {
		slot = static_cast<size_t>(std::min_element(cacheAges.begin(), cacheAges.end()) - cacheAges.begin());
		cache[slot].reset();
	}
	const size_t capacity = static_cast<size_t>(maxChars) + 1;
	const size_t expected = sizeof(LineLayout) + capacity * 2;
	TrimToBudget(nullptr, expected);
	auto result = std::make_shared<LineLayout>(lineNumber, maxChars);
	cache[slot] = result;
	cacheAges[slot] = cacheClock;
	return result;
}

]=])
        _litetext_window_storage(content)
    elseif(name STREQUAL "EditView.cxx")
        # 只在排版副本上叠加字形，词法器的原始样式字节始终不变。
        # 与 TextAnnotations.cpp 的指示器 13、字形样式区 160..215（7 组 × 8 色）对应。
        _litetext_scintilla_replace(content
            "model.pdoc->GetStyleRange(ll->styles.get(), posLineStart, lineLength);"
            [=[
model.pdoc->GetStyleRange(ll->styles.get(), posLineStart, lineLength);
		for (const auto *mark : model.pdoc->decorations->View()) {
			if (mark->Indicator() != 13) continue;
			for (auto at = posLineStart; at < posLineEnd;) {
				const auto end = std::min(posLineEnd, mark->EndRun(at));
				if (end <= at) break;
				const int flags = mark->ValueAt(at);
				if (flags > 0 && flags <= 7) {
					const int base = 160 + (flags - 1) * 8;
					for (auto i = at - posLineStart; i < end - posLineStart;) {
						const auto original = ll->styles[i];
						int variant = base;
						for (int k = 0; k < 8; ++k) {
							if (vstyle.styles[base+k].fore == vstyle.styles[original].fore) {
								variant = base+k;
								break;
							}
						}
						do {
							ll->styles.set(i++, static_cast<unsigned char>(variant));
						} while (i < end - posLineStart && ll->styles[i] == original);
					}
				}
				at = end;
			}
			break;
		}]=])
        _litetext_scintilla_replace(content
            "\t\tll->ClearPositions();"
            [=[
		if (!callerMultiThreaded && !ll->PositionMemoryBytes())
			llc.TrimToBudget(ll, (static_cast<size_t>(ll->maxLineLength) + 2) * sizeof(XWidth));
		ll->ClearPositions();]=])
        # 绘制时原生分段器会从视口回溯到同样式的行首，再向右扫描到样式末尾。
        # 仅对已验证的等宽 ASCII 行裁剪前景和背景的绘制范围，保留两侧的上下文。
        _litetext_scintilla_replace(content
            "\tconst XYPOSITION xStartVisible = subLineStart - xStart;"
            [=[
	const XYPOSITION xStartVisible = subLineStart - xStart;
	if (ll->HasUniformPositions()) {
		const Sci::Position padding = BreakFinder::lengthEachSubdivision;
		const Sci::Position left = ll->FindBefore(xStartVisible, Range(lineRange));
		const Sci::Position right = ll->FindBefore(xStartVisible + rcLine.right, Range(lineRange));
		lineRange = ForwardRange(std::max(lineRange.First(), left - padding),
			std::min(lineRange.Last(), right + padding + 1));
		inIndentation = inIndentation && lineRange.First() < ll->uniformIndentEnd;
	}]=])
        _litetext_scintilla_replace(content
            "\twidth = std::max(width, minimumWidth);"
            [=[
	width = std::max(width, minimumWidth);
	if (ll->HasUniformPositions()) {
		const Style &style = vstyle.styles[ll->styles[ll->styles.offset]];
		if (ll->validity == LineLayout::ValidLevel::checkTextAndStyle ||
			width != LineLayout::wrapWidthInfinite || vstyle.wrap.state != Wrap::None ||
			vstyle.viewEOL || model.BidirectionalEnabled() || vstyle.someStylesForceCase ||
			!style.monospaceASCII || !style.visible || style.italic ||
			ll->UniformPositionWidth() != static_cast<XWidth>(style.monospaceCharacterWidth)) {
			ll->validity = LineLayout::ValidLevel::invalid;
		}
	}]=])
        set(_litetext_measure_first "\t\t// Layout the line, determining the position of each character,")
        set(_litetext_measure_end "\t\tll->validity = LineLayout::ValidLevel::positions;")
        string(FIND "${content}" "${_litetext_measure_first}" _litetext_measure_start)
        string(FIND "${content}" "${_litetext_measure_end}" _litetext_measure_finish)
        if(_litetext_measure_start EQUAL -1 OR _litetext_measure_finish EQUAL -1)
            message(FATAL_ERROR "Scintilla 长行排版函数已变化，请检查快速路径")
        endif()
        math(EXPR _litetext_measure_length "${_litetext_measure_finish} - ${_litetext_measure_start}")
        string(SUBSTRING "${content}" ${_litetext_measure_start} ${_litetext_measure_length} _litetext_measure_original)
        set(_litetext_measure_prefix [=[
		ll->numCharsInLine = numCharsInLine;
		ll->numCharsBeforeEOL = numCharsBeforeEOL;
		const Style &singleStyle = vstyle.styles[ll->styles[0]];
		// float 字宽最多24个有效位，2^27字节以内用 double 乘法保持逐字节累计的精度。
		bool uniform = numCharsInLine > 8192 && numCharsInLine <= 128 * 1024 * 1024 &&
			width == LineLayout::wrapWidthInfinite && vstyle.wrap.state == Wrap::None &&
			!vstyle.viewEOL && !model.BidirectionalEnabled() && !vstyle.someStylesForceCase &&
			model.pdoc->dbcsCodePage == CpUtf8 && singleStyle.monospaceASCII && singleStyle.visible &&
			!singleStyle.italic && singleStyle.monospaceCharacterWidth > 0 &&
			std::isfinite(singleStyle.monospaceCharacterWidth);
		for (unsigned char ch = ' '; uniform && ch <= '~'; ++ch) {
			if (model.reprs->MayContain(ch)) uniform = false;
		}
		if (uniform) {
			// 无逐字节的分支和函数调用，允许编译器用向量指令验证字符及样式。
			unsigned int different = 0;
			for (int i = 0; i < numCharsInLine; ++i) {
				different |= ll->styles[i] ^ ll->styles[0];
				different |= static_cast<unsigned char>(ll->chars[i] - ' ') > ('~' - ' ');
			}
			uniform = !different;
		}
		if (uniform) {
			ll->uniformIndentEnd = 0;
			while (ll->uniformIndentEnd < numCharsInLine && ll->chars[ll->uniformIndentEnd] == ' ')
				++ll->uniformIndentEnd;
			ll->SetUniformPositions(static_cast<XWidth>(singleStyle.monospaceCharacterWidth));
		} else {
]=])
        set(_litetext_measure_replacement "${_litetext_measure_prefix}${_litetext_measure_original}\t\t}\n\n")
        _litetext_scintilla_replace(content "${_litetext_measure_original}" "${_litetext_measure_replacement}")
        _litetext_scintilla_replace(content
            "\t\tll->validity = LineLayout::ValidLevel::lines;\n\t}\n}\n\n// Fill the LineLayout bidirectional"
            "\t\tll->validity = LineLayout::ValidLevel::lines;\n\t}\n\tif (!callerMultiThreaded) llc.TrimToBudget(ll);\n}\n\n// Fill the LineLayout bidirectional")
        _litetext_window_layout(content)
        set(_before_bidi "${content}")
        string(REGEX REPLACE "(\t+)UpdateBidiData\\(model, (vs|vsDraw), ll.get\\(\\)\\);"
            "\\1UpdateBidiData(model, \\2, ll.get());\n\\1llc.TrimToBudget(ll.get());" content "${content}")
        if(_before_bidi STREQUAL content)
            message(FATAL_ERROR "未匹配到 Scintilla 双向文本布局缓存补丁")
        endif()
    endif()
    file(CONFIGURE OUTPUT "${SCINTILLA_LONG_LINE_CORE_DIR}/${name}" CONTENT "@content@" @ONLY)
endforeach()
set(SCINTILLA_CORE_SOURCES "${_litetext_new_core_sources}")
