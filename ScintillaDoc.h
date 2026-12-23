#pragma once
#include "StdAfx.h"

#include <string>

#ifndef SCI_ALLOCATELINES
#define SCI_ALLOCATELINES 2089
#endif

struct ScintillaDoc {
	HWND hCurrentEditView;

	bool inSelection;

	struct sciWorkText {
		char* text;
		intptr_t length;
		intptr_t selstart;
		bool owned = true;	// false when text is a direct pointer to the editor's own buffer

		operator bool() {
			return text != NULL;
		}

		void FreeMemory() {
			if (text && owned) {
				delete[] text;
			}
			text = NULL;
		}
	};

	ScintillaDoc(HWND scHandle) {
		hCurrentEditView = scHandle;
		inSelection = false;
	}

	bool IsReadOnly() {
		return 0 != (int) ::SendMessage(hCurrentEditView, SCI_GETREADONLY, 0, 0);
	}

	int GetTabWidth() {
		int tabwidth = (int) ::SendMessage(hCurrentEditView, SCI_GETTABWIDTH, 0, 0);
		if (tabwidth <= 0) tabwidth = 4;
		
		return tabwidth;
	}

	bool UseTabs() {
		return (bool) ::SendMessage(hCurrentEditView, SCI_GETUSETABS, 0, 0);
	}

	std::string Tab() {
		if (UseTabs()) {
			return "\t";
		}
		else {
			std::string tab;
			int tabwidth = GetTabWidth();
			for (int i = 0; i < tabwidth; i++) {
				tab.append(" ");
			}

			return tab;
		}
	}
	
	std::string EOL() {
		int eol = (int) ::SendMessage(hCurrentEditView, SCI_GETEOLMODE, 0, 0);
		switch (eol) {
			case SC_EOL_CR:		return "\r";
			case SC_EOL_LF:		return "\n";
			case SC_EOL_CRLF:
			default:			return "\r\n";
		}
	}

	Sci_PositionCR SelectionStart() {
		return (Sci_PositionCR) ::SendMessage(hCurrentEditView, SCI_GETSELECTIONSTART, 0, 0);
	}

	Sci_PositionCR SelectionEnd() {
		return (Sci_PositionCR) ::SendMessage(hCurrentEditView, SCI_GETSELECTIONEND, 0, 0);
	}

	void SetCurrentPosition(Sci_PositionCR selstart) {
		::SendMessage(hCurrentEditView, SCI_SETCURRENTPOS, selstart, 0);
	}

	void SetAnchor(Sci_PositionCR selend) {
		::SendMessage(hCurrentEditView, SCI_SETANCHOR, selend, 0);
	}

	void ClearAll() {
		::SendMessage(hCurrentEditView, SCI_CLEARALL, 0, 0);
	}

	void SetText(const char* text) {
		::SendMessage(hCurrentEditView, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
	}

	void ReplaceSelection(const char* text) {
		::SendMessage(hCurrentEditView, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(text));
	}

	Sci_PositionCR GetTextLength() {
		return (Sci_PositionCR) ::SendMessage(hCurrentEditView, SCI_GETLENGTH, 0, 0);
	}

	char *GetSelectedText(size_t length) {
		char *text = new char[length + sizeof(char)];
		if (text == NULL) return false;  // allocation error, abort check;
		text[length] = 0;
		::SendMessage(hCurrentEditView, SCI_GETSELTEXT, 0, reinterpret_cast<LPARAM>(text));
		return text;
	}

	char* GetTextPointer() {
		return reinterpret_cast<char*>(::SendMessage(hCurrentEditView, SCI_GETCHARACTERPOINTER, 0, 0));
	}

	sciWorkText GetSelectedText() {
		auto selstart = SelectionStart();
		auto selend = SelectionEnd();
		if (selend > selstart) {
			auto len = selend - selstart;
			return { GetSelectedText(len), (intptr_t) len, (intptr_t)selstart };
		}
		return { NULL,0,0 };
	}

	char* GetText(Sci_PositionCR length) {
		char *text = new char[length + sizeof(char)];
		if (text == NULL) return false;  // allocation error, abort check
		text[length] = 0;
		::SendMessage(hCurrentEditView, SCI_GETTEXT, length + sizeof(char), reinterpret_cast<LPARAM>(text));
		return text;
	}

	size_t GetText(Sci_PositionCR offset, char *target, Sci_PositionCR length) {
		if (target == NULL) return 0;  // allocation error, abort check
		auto max = GetTextLength();

		if (offset >= max) return 0;

		Sci_TextRange range;
		range.chrg.cpMin = offset;
		range.chrg.cpMax = offset+length;
		range.lpstrText = target;

		if (range.chrg.cpMax > (Sci_PositionCR)max) {
			range.chrg.cpMax = (Sci_PositionCR)max;
		}
		

		return ::SendMessage(hCurrentEditView, SCI_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range));
	}

	/*
	* Get the text to work on: the selection if any, otherwise the whole document.
	* The whole document is not copied: the returned pointer is read only, and it is valid
	* until the document is modified.
	*/
	sciWorkText GetWorkText() {
		auto selstart = this->SelectionStart();
		auto selend = this->SelectionEnd();

		sciWorkText ret;

		if (selend > selstart) { // selection
			ret.length = selend - selstart;
			inSelection = true;
			ret.text = this->GetSelectedText(ret.length);
			ret.selstart = selstart;
		}
		else {
			ret.length = this->GetTextLength();
			inSelection = false;
			ret.text = this->GetTextPointer();
			ret.owned = false;
			ret.selstart = -1;
		}

		return ret;
	}

	void SetWorkText(const char* text) {
		if (inSelection) {
			this->ReplaceSelection(text);
		}
		else {
			this->SetText(text);
		}
	}

	/*
	* Same as above with a known length and number of line feeds. The whole document is replaced as a single undoable
	* action. The text must be null terminated and must not come from GetTextPointer().
	*/
	void SetWorkText(const char* text, size_t length, size_t lineFeeds) {
		if (inSelection) {
			this->ReplaceSelection(text);
			return;
		}

		// Reserving the memory for the text and for the lines is faster than SCI_SETTEXT or
		// SCI_REPLACETARGET, which make the editor's buffers grow several times
		::SendMessage(hCurrentEditView, SCI_BEGINUNDOACTION, 0, 0);
		this->ClearAll();
		::SendMessage(hCurrentEditView, SCI_ALLOCATE, length + 1024, 0);
		::SendMessage(hCurrentEditView, SCI_ALLOCATELINES, lineFeeds + 16, 0);	// ignored by old Scintilla versions
		::SendMessage(hCurrentEditView, SCI_APPENDTEXT, length, reinterpret_cast<LPARAM>(text));
		::SendMessage(hCurrentEditView, SCI_ENDUNDOACTION, 0, 0);
	}

	/*
	* Release the layout of displayed lines, which is computed again when needed. The layout of
	* a very long line takes several times the size of the document (6 GB for 1 GB of text on a
	* single line), so it is better to release it before working on a big document.
	*/
	void ReleaseLayoutCache() {
		LRESULT mode = ::SendMessage(hCurrentEditView, SCI_GETLAYOUTCACHE, 0, 0);
		::SendMessage(hCurrentEditView, SCI_SETLAYOUTCACHE, SC_CACHE_NONE, 0);
		::SendMessage(hCurrentEditView, SCI_SETLAYOUTCACHE, mode, 0);
	}

	void SetXOffset(int offset = 0) {
		::SendMessage(hCurrentEditView, SCI_SETXOFFSET, offset, 0);
	}

	void SetScrollWidth(int width) {
		::SendMessage(hCurrentEditView, SCI_SETSCROLLWIDTH, width, 0);
	}

	void EmptyUndoBuffer() {
		::SendMessage(hCurrentEditView, SCI_EMPTYUNDOBUFFER, 0, 0);
	}
};
