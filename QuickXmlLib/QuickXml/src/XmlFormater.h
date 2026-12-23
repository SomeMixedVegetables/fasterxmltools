#pragma once

#include <algorithm>
#include <cstring>
#include <sstream>
#include <vector>
#include <map>
#include <memory>
#include <string>
#include "XmlParser.h"

#define XPATH_MODE_BASIC				(1 << 0)
#define XPATH_MODE_WITHNAMESPACE		(1 << 1)
#define XPATH_MODE_KEEPIDATTRIBUTE		(1 << 2)
#define XPATH_MODE_WITHNODEINDEX		(1 << 3)

namespace QuickXml {
	struct XmlFormaterParamsType {
		std::string indentChars = "\t";		// indentation char(s)
		std::string eolChars = "\n";		// end of line char(s)
		size_t maxIndentLevel = 255;		// max indent level (0 == unlimited)
		bool ensureConformity = true;		// make the formater respect conformity
		bool autoCloseTags = false;			// make the formater change tags like <a></a> into <a/>
		bool indentAttributes = false;		// make the formater display attributes on separated lines
		bool indentOnly = false;			// make the formater keep the existing linebreaks and only adjust indentation
		bool applySpacePreserve = false;    // make the formater apply the xml:space="preserve" when defined
		size_t minParallelLength = 4 * 1024 * 1024;	// documents from this length are formated by several threads

		std::vector<std::string> identityAttribues;	// a vector of attributes considered as identity (see setIdentityAttributes)
		bool dumpIdAttributesName = true;	// make the currentPath dump the identity attributes name (when XPATH_MODE_KEEPIDATTRIBUTE active)
	};

	struct XmlFormaterKeyValType {
		std::string key;
		std::string val;
	};

	struct XmlFormaterXPathEntry {
		std::string name;
		size_t position;
		std::string attr;					// last attribute parsed
		std::vector<XmlFormaterKeyValType> attributes;	// ident attributes 
	};

	/*
	* The formater output. Formating a big document emits hundreds of millions of tiny strings,
	* so they must be as cheap as possible:
	* - consecutive pieces of the source text are gathered, then copied all at once
	* - the buffer is a string which is larger than its content, and finish() adjusts its size
	*/
	class XmlOutput {
		std::string buffer;
		char* cursor = NULL;			// where to write in buffer
		char* limit = NULL;				// the end of buffer
		const char* runStart = NULL;	// piece of source text which is not copied yet
		const char* runEnd = NULL;

		// the finished text, when it was not written by this object (see allocateText)
		std::unique_ptr<char[]> text;
		size_t textLength = 0;
		size_t textLineFeeds = 0;

		void grow(size_t size) {
			size_t used = (this->cursor == NULL ? 0 : this->cursor - this->buffer.data());
			this->buffer.resize(used + size + used / 2 + 256);
			this->cursor = &this->buffer[0] + used;
			this->limit = &this->buffer[0] + this->buffer.size();
		}

		// copy without calling memcpy for short texts, which are the most common
		void copy(const char* chars, size_t size) {
			if ((size_t)(this->limit - this->cursor) < size) this->grow(size);
			char* target = this->cursor;
			this->cursor += size;
			if (size > 32) {
				memcpy(target, chars, size);
			}
			else if (size >= 16) {
				memcpy(target, chars, 16);
				memcpy(target + size - 16, chars + size - 16, 16);
			}
			else if (size >= 8) {
				memcpy(target, chars, 8);
				memcpy(target + size - 8, chars + size - 8, 8);
			}
			else {
				while (size-- > 0) *target++ = *chars++;
			}
		}

		void flushRun() {
			if (this->runEnd != this->runStart) this->copy(this->runStart, this->runEnd - this->runStart);
			this->runStart = this->runEnd = NULL;
		}
	public:
		XmlOutput() = default;
		XmlOutput(const XmlOutput&) = delete;
		XmlOutput& operator=(const XmlOutput&) = delete;

		// write a piece of the source text; it must remain valid until finish()
		void writeSource(const char* chars, size_t size) {
			if (chars != this->runEnd) {
				this->flushRun();
				this->runStart = chars;
			}
			this->runEnd = chars + size;
		}

		// write a space, which might be the one preceding the given piece of source text
		void writeSpaceBefore(const char* chars) {
			if (this->runEnd != NULL && this->runEnd + 1 == chars && *this->runEnd == ' ') ++this->runEnd;
			else *this << ' ';
		}

		void write(const char* chars, size_t size) {
			this->flushRun();
			this->copy(chars, size);
		}

		void fill(size_t num, char c) {
			this->flushRun();
			if ((size_t)(this->limit - this->cursor) < num) this->grow(num);
			memset(this->cursor, c, num);
			this->cursor += num;
		}

		// prepare the buffer for a text of about given size; the previous buffer is used again if possible
		void start(size_t size) {
			this->text.reset();
			this->runStart = this->runEnd = NULL;
			if (this->buffer.size() < size) {
				std::string().swap(this->buffer);
				this->buffer.resize(size);
			}
			this->cursor = &this->buffer[0];
			this->limit = this->cursor + this->buffer.size();
		}

		// access to the text written since start(), without ending the writing
		const char* written(size_t& size) {
			this->flushRun();
			size = this->cursor - this->buffer.data();
			return this->buffer.data();
		}

		// release the memory
		void reset() {
			std::string().swap(this->buffer);
			this->text.reset();
			this->textLength = 0;
			this->cursor = this->limit = NULL;
			this->runStart = this->runEnd = NULL;
		}

		// end of writing
		void finish() {
			this->flushRun();
			this->buffer.resize(this->cursor == NULL ? 0 : this->cursor - this->buffer.data());
			this->cursor = this->limit = NULL;
		}

		// define the finished text without using write functions: the caller fills the returned buffer,
		// then gives the real length to setTextLength()
		char* allocateText(size_t length) {
			this->reset();
			this->text.reset(new char[length + 1]);	// not initialized, on purpose
			this->text[length] = '\0';
			this->textLength = length;
			return this->text.get();
		}

		void setTextLength(size_t length, size_t lineFeeds) {
			this->text[length] = '\0';
			this->textLength = length;
			this->textLineFeeds = lineFeeds;
		}

		// access to finished text (null terminated), without copy; it remains valid until next formating
		const char* data() const { return this->text ? this->text.get() : this->buffer.c_str(); }
		size_t length() const { return this->text ? this->textLength : this->buffer.length(); }

		// get the number of line feeds in finished text
		size_t countLineFeeds() const {
			return this->text ? this->textLineFeeds : std::count(this->buffer.begin(), this->buffer.end(), '\n');
		}

		// get a copy of the finished text; prefer data() for big documents
		std::string str() const { return std::string(this->data(), this->length()); }

		XmlOutput& operator<<(char c) { this->write(&c, 1); return *this; }
		XmlOutput& operator<<(const char* text) { this->write(text, strlen(text)); return *this; }
		XmlOutput& operator<<(const std::string& text) { this->write(text.data(), text.size()); return *this; }
		XmlOutput& operator<<(size_t number) { return *this << std::to_string(number); }
	};

	class XmlFormater {
		XmlParser* parser = NULL;

		XmlFormaterParamsType params;

		XmlOutput out;
		std::string indentation;            // cached indentation, grows with the deepest level
		const char* srcText = NULL;         // the source data
		size_t srcLength = 0;               // the source data length
		size_t indentLevel;                 // the real applied indent level
		size_t levelCounter;                // the level counter

		bool isIdentAttribute(std::string attr);

		/*
		* Adds an EOL char to output stream
		*/
		void writeEOL();

		/*
		* Write indentations to output stream. The indentation depends on indentLevel variable.
		*/
		void writeIndentation();

		/*
		* Change the current indentLevel. The function maintains the level in limits [0 .. params.maxIndentLevel]
		* @param change The direction of change. Value +1 increase the indent level; value -1 decrease the indent level.
		*/
		void updateIndentLevel(int change);

		/*
		* Format the text sequentially, into output buffer.
		* @param startLevel The indentation level at the beginning of the text
		* @param previousTokenType The type of the token preceding the text (Undefined for a whole document)
		*/
		void linearizeText(size_t startLevel, XmlTokenType previousTokenType);
		void prettyPrintText(size_t startLevel, XmlTokenType previousTokenType);

		/*
		* Format the document. Big documents are split, and parts are formated by several threads.
		* @param formatText The function to apply (linearizeText or prettyPrintText)
		*/
		void format(void (XmlFormater::* formatText)(size_t, XmlTokenType));

		/*
		* A fast version of prettyPrintText, limited to common and well-formed xml. It gives up as soon
		* as it meets something else (declarations, malformed tags, attributes without value, ...)
		* @tparam Write true: format the text; false: only compute the level changes
		* @param start The position where to start
		* @param previousTokenType The type of the token preceding the text (Undefined for a whole document)
		* @param boundaries When not NULL, stop on the first of these positions which follows a closing tag
		* @param boundary The index of reached boundary, or boundaries->size() at the end of text
		* @param levelChange, lowestLevel See XmlParser::scanUntilBoundary
		* @return false if it gave up; in this case, nothing written nor computed is usable
		*/
		template <bool Write>
		bool prettyPrintSimpleText(size_t start, XmlTokenType previousTokenType, const std::vector<size_t>* boundaries,
			size_t& boundary, ptrdiff_t& levelChange, ptrdiff_t& lowestLevel);

		// prettyPrintText, preceded by an attempt with the fast version
		void prettyPrintAnyText(size_t startLevel, XmlTokenType previousTokenType);

		// change the text to format, but keep the parameters and the output buffer
		void setText(const char* data, size_t length);
	public:
		/*
		* Constructor
		* @param data The source data
		* @param length The source data length
		*/
		XmlFormater(const char* data, size_t length);

		/*
		* Constructor
		* @param data The source data
		* @param length The source data length
		* @param params The formater params
		*/
		XmlFormater(const char* data, size_t length, XmlFormaterParamsType params);

		/*
		/ Destructor
		*/
		~XmlFormater();

		/*
		* Initialize the formater with input data
		* @param data The source data
		* @param length The source data length
		*/
		void init(const char* data, size_t length);

		/*
		* Initialize the formater with input data
		* @param data The source data
		* @param length The source data length
		* @param params The formater params
		*/
		void init(const char* data, size_t length, XmlFormaterParamsType params);

		/*
		* Make internal parameters ready for formating
		*/
		void reset();

		/*
		* Generates a string containing a list of recognized tokens
		* This method has no other goal that help for debug
		* @param separator The tokens names separator (default is '/')
		* @param detailed Indicates that output should include data
		* @return A string-reprensentation of all data tokens
		*/
		std::string debugTokens(std::string separator = "/", bool detailed = false);

		/*
		* Performs linearize formating
		* @return A reference to the buffer containing the formated string
		*/
		XmlOutput* linearize();

		/*
		* Performs pretty print formating
		* @return A reference to the buffer containing the formated string
		*/
		XmlOutput* prettyPrint();

		/*
		* Construct the path of given position
		* @param posiiton The reference position to construct path for
		* @param xpathMode The xpath extraction mode
		* @return The constructed path
		*/
		XmlOutput* currentPath(size_t position, int xpathMode = XPATH_MODE_WITHNAMESPACE);

		/*
		* Construct a default formater parameters object
		* @return A default parameters set for formater
		*/
		static XmlFormaterParamsType getDefaultParams();
	};
}