# 只适配构建目录中的 Scintilla，继续使用其原生断字、样式叠加和字体测量。
configure_file("${CMAKE_SOURCE_DIR}/src/adapters/ScintillaLineWindow.h"
    "${SCINTILLA_LONG_LINE_CORE_DIR}/ScintillaLineWindow.h" COPYONLY)

function(_litetext_window_header variable)
    set(body "${${variable}}")
    _litetext_scintilla_replace(body "#define POSITIONCACHE_H" "#define POSITIONCACHE_H\n#include \"ScintillaLineWindow.h\"")
    _litetext_scintilla_replace(body "void SetUniformPositions(" "LineWindow window;\n\tint positionHint = -1;\n\tvoid SetUniformPositions(")
    _litetext_scintilla_replace(body "std::unique_ptr<char[]> chars;" "LineWindowBuffer<char> chars;")
    _litetext_scintilla_replace(body "std::unique_ptr<unsigned char[]> styles;" "LineWindowBuffer<unsigned char> styles;")
    _litetext_scintilla_replace(body "void Resize(int maxLineLength_);"
        "void Resize(int maxLineLength_);\n\tvoid EnsureStorage(int length);")
    set(${variable} "${body}" PARENT_SCOPE)
endfunction()

function(_litetext_window_storage variable)
    set(body "${${variable}}")
    _litetext_scintilla_replace_range(body "void LineLayout::Resize(int maxLineLength_) {" "\t\tlineStarts.reset();" [=[
void LineLayout::EnsureStorage(int length) {
	if (chars.size > length) return;
	chars.allocate(length + 1);
	styles.allocate(length + 1);
	SetSize(static_cast<size_t>(length) + 2);
}

void LineLayout::Resize(int maxLineLength_) {
	if (maxLineLength_ > maxLineLength) {
		EnsureStorage(LineWindow::allocation(maxLineLength_));
]=])
    _litetext_scintilla_replace(body "Clear(maxLineLength + 2);" "Clear(static_cast<size_t>(chars.size) + 1);")
    _litetext_scintilla_replace(body "styles[braceOffset] = bracesMatchStyle;"
        "styles.set(braceOffset, bracesMatchStyle);")
    foreach(index IN ITEMS 0 1)
        _litetext_scintilla_replace(body "styles[braceOffset] = bracePreviousStyles[${index}];"
            "styles.set(braceOffset, bracePreviousStyles[${index}]);")
    endforeach()
    _litetext_scintilla_replace(body "const size_t capacity = static_cast<size_t>(maxLineLength) + 1;"
        "const size_t capacity = static_cast<size_t>(chars.size);")
    _litetext_scintilla_replace(body "const size_t capacity = static_cast<size_t>(maxChars) + 1;"
        "const size_t capacity = static_cast<size_t>(LineWindow::allocation(maxChars)) + 1;")
    _litetext_scintilla_replace(body "if (cache[i]->CanHold(lineNumber, maxChars)) {" [=[
		if (cache[i]->window.active() && maxChars > cache[i]->maxLineLength) {
			cache[i]->Resize(maxChars);
			cache[i]->Invalidate(LineLayout::ValidLevel::invalid);
		}
		if (cache[i]->CanHold(lineNumber, maxChars)) {]=])
    _litetext_scintilla_replace(body
        "return (uniformPositions ? 0.0 : positions[index]) + (characterWidthMean * static_cast<XYPOSITION>(index));"
        [=[
	double origin = 0;
	if (window.active()) {
		if (index < window.first) return index * window.left / window.first;
		if (index > window.last) {
			if (window.last == window.length) return window.right;
			return window.right + (index - window.last) * (window.extent - window.right) / (window.length - window.last);
		}
		origin = window.left;
		index -= window.first;
	}
	return origin + (uniformPositions ? 0.0 : positions[index]) + characterWidthMean * index;]=])
    set(${variable} "${body}" PARENT_SCOPE)
endfunction()

function(_litetext_window_layout variable)
    set(body "${${variable}}")
    _litetext_scintilla_replace(body
        "ll->chars[charInLine] = CaseForce(vstyle.styles[ll->styles[charInLine]].caseForce, chDoc, chPrevious);"
        "ll->chars.set(charInLine, CaseForce(vstyle.styles[ll->styles[charInLine]].caseForce, chDoc, chPrevious));")
    _litetext_scintilla_replace(body "ll->chars[numCharsInLine] = 0;" "ll->chars.set(numCharsInLine, 0);")
    _litetext_scintilla_replace(body "ll->styles[numCharsInLine] = styleByteLast;" "ll->styles.set(numCharsInLine, styleByteLast);")
    _litetext_scintilla_replace(body [=[
	const Sci::Position posLineStart = model.pdoc->LineStart(line);
	const Sci::Position posLineEnd = std::min(model.pdoc->LineStart(line + 1), posLineStart + ll->maxLineLength);]=] [=[
	Sci::Position posLineStart = model.pdoc->LineStart(line);
	Sci::Position posLineEnd = std::min(model.pdoc->LineStart(line + 1), posLineStart + ll->maxLineLength);
	LineWindow::Plan plan;
	const int hint = ll->positionHint;
	ll->positionHint = -1;
	if (ll->maxLineLength > LineWindow::threshold) {
		const int length = static_cast<int>(model.pdoc->LineEnd(line) - posLineStart);
		if (length > LineWindow::threshold && width == LineLayout::wrapWidthInfinite &&
			vstyle.wrap.state == Wrap::None && !vstyle.viewEOL && !model.BidirectionalEnabled() &&
			model.pdoc->dbcsCodePage == CpUtf8 && !callerMultiThreaded) {
			if (ll->window.prepare(plan, *ll, model, posLineStart, length, hint, vstyle.aveCharWidth)) return;
			posLineEnd = posLineStart + plan.last;
			posLineStart += plan.first;
		} else {
			ll->EnsureStorage(static_cast<int>(posLineEnd - posLineStart));
		}
		if (plan.length || ll->window.active()) {
			ll->validity = LineLayout::ValidLevel::invalid;
			ll->window = {};
			ll->chars.offset = ll->styles.offset = 0;
		}
	}]=])
    _litetext_scintilla_replace(body
        "const int numCharsBeforeEOL = static_cast<int>(model.pdoc->LineEnd(line) - posLineStart);"
        "const int numCharsBeforeEOL = plan.length ? lineLength : static_cast<int>(model.pdoc->LineEnd(line) - posLineStart);")
    _litetext_scintilla_replace(body "static_cast<size_t>(ll->maxLineLength) + 2" "static_cast<size_t>(ll->chars.size) + 1")
    _litetext_scintilla_replace(body "if (!callerMultiThreaded) llc.TrimToBudget(ll);"
        "if (plan.length) ll->window.commit(plan, *ll);\n\tif (!callerMultiThreaded) llc.TrimToBudget(ll);")
    _litetext_scintilla_replace(body [=[
		LayoutLine(model, surface, vs, ll.get(), model.wrapWidth);
		pt = ll->PointFromPosition(posInLine, vs.lineHeight, pe);]=] [=[
		ll->positionHint = posInLine;
		LayoutLine(model, surface, vs, ll.get(), model.wrapWidth);
		pt = ll->PointFromPosition(posInLine, vs.lineHeight, pe);]=])
    _litetext_scintilla_replace(body [=[
	if (ll->HasUniformPositions()) {
		const Sci::Position padding = BreakFinder::lengthEachSubdivision;]=] [=[
	if (ll->window.active()) {
		lineRange = ForwardRange(ll->window.first, ll->window.last);
		inIndentation = ll->window.first == 0;
	} else if (ll->HasUniformPositions()) {
		const Sci::Position padding = BreakFinder::lengthEachSubdivision;]=])
    set(${variable} "${body}" PARENT_SCOPE)
endfunction()
