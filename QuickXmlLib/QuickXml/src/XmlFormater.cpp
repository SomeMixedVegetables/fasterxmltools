#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <future>
#include <mutex>
#include <thread>
#include "XmlFormater.h"

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <emmintrin.h>
#include <intrin.h>
#define QUICKXML_SSE2
#endif

namespace QuickXml {
	/*
	* Remove leading and trailing whitespaces, without copying the text
	* @param chars The text; moved to the first kept char
	* @param size The text length; updated to the number of kept chars
	* @param trimLineBreaks Indicates if line breaks are trimmed too
	*/
	static inline void trimView(const char*& chars, size_t& size, bool trimLineBreaks) {
		auto isTrimmed = [trimLineBreaks](char ch) {
			return ch == ' ' || ch == '\t' || (trimLineBreaks && (ch == '\r' || ch == '\n'));
		};
		while (size > 0 && isTrimmed(chars[0])) { ++chars; --size; }
		while (size > 0 && isTrimmed(chars[size - 1])) --size;
	}

	static inline std::string to_lowercase(std::string text) {
		std::transform(text.begin(), text.end(), text.begin(), std::tolower);
		return text;
	}

	static inline bool ends_with(std::string const& text, std::string const& suffix) {
		if (text.length() >= suffix.length()) {
			return (0 == text.compare(text.length() - suffix.length(), suffix.length(), suffix));
		}
		else {
			return false;
		}
	}

	bool XmlFormater::isIdentAttribute(std::string attr) {
		for (std::vector<std::string>::iterator it = this->params.identityAttribues.begin(); it != this->params.identityAttribues.end(); ++it) {
			std::string lw_attr = to_lowercase(attr);
			if (!lw_attr.compare(*it) || ends_with(lw_attr, ":" + *it)) {
				return true;
			}
		}

		return false;
	}

	XmlFormater::XmlFormater(const char* data, size_t length) {
		this->init(data, length, this->getDefaultParams());
	}

	XmlFormater::XmlFormater(const char* data, size_t length, XmlFormaterParamsType params) {
		this->init(data, length, params);
	}

	XmlFormater::~XmlFormater() {
		this->reset();
		if (this->parser != NULL) {
			delete this->parser;
		}
	}

	void XmlFormater::init(const char* data, size_t length) {
		this->init(data, length, this->getDefaultParams());
	}

	void XmlFormater::init(const char* data, size_t length, XmlFormaterParamsType params) {
		if (this->parser != NULL) {
			delete this->parser;
		}

		this->parser = new XmlParser(data, length);
		this->srcText = data;
		this->srcLength = length;
		this->params = params;
		this->indentation.clear();
		this->reset();
	}

	void XmlFormater::reset() {
		this->indentLevel = 0;
		this->levelCounter = 0;
		this->out.reset();
	}

	std::string XmlFormater::debugTokens(std::string separator, bool detailed) {
		this->reset();
		this->parser->reset();

		XmlToken token;
		std::stringstream out;

		while ((token = this->parser->parseNext()).type != XmlTokenType::EndOfFile) {
			out << separator << this->parser->getTokenName();

			if (detailed) {
				out << ": ";
				out.write(token.chars, token.size);
			}
		}

		// return result after having removed the firt '/'
		return out.str().erase(0, separator.length());
	}

	/*
	* Same as memchr. Texts are often very short, and in this case it is worth avoiding the call.
	*/
	static inline const char* findChar(const char* cursor, const char* end, char character) {
#ifdef QUICKXML_SSE2
		const __m128i searched = _mm_set1_epi8(character);
		for (int i = 0; i < 4 && end - cursor >= 16; ++i, cursor += 16) {
			int mask = _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)cursor), searched));
			if (mask != 0) {
				unsigned long index;
				_BitScanForward(&index, mask);
				return cursor + index;
			}
		}
#endif
		return (const char*)memchr(cursor, character, end - cursor);
	}

	static inline bool isBlankOrLineBreak(char ch) {
		return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
	}

	// Chars which end a tag name or an attribute name, or which are suspicious in it
	struct NameEndChars {
		bool contains[256] = { false };
		NameEndChars() {
			for (const char* c = " \t\r\n/>=<\"'"; *c; ++c) contains[(unsigned char)*c] = true;
			contains[0] = true;
		}
	};
	static const NameEndChars nameEndChars;

	template <bool Write>
	bool XmlFormater::prettyPrintSimpleText(size_t start, XmlTokenType previousTokenType, const std::vector<size_t>* boundaries,
		size_t& boundary, ptrdiff_t& levelChange, ptrdiff_t& lowestLevel) {
		const int inlineTypes = XmlTokenType::Text | XmlTokenType::CDATA | XmlTokenType::Undefined;
		const char* cursor = this->srcText + start;
		const char* const end = this->srcText + this->srcLength;
		int last = previousTokenType;
		ptrdiff_t level = 0, lowest = 0;
		size_t nextBoundary = 0;
		if (boundaries != NULL) {
			nextBoundary = std::upper_bound(boundaries->begin(), boundaries->end(), start) - boundaries->begin();
		}

		// read a closing tag; cursor is on its first char
		auto skipClosingTag = [&]() {
			cursor += 2;
			while (cursor < end && !nameEndChars.contains[(unsigned char)*cursor]) ++cursor;
			if (cursor >= end || *cursor != '>') return false;
			++cursor;
			return true;
		};

		// indicates if the end of closing tag is a boundary
		auto isBoundary = [&]() {
			if (Write || boundaries == NULL) return false;
			size_t position = cursor - this->srcText;
			while (nextBoundary < boundaries->size() && (*boundaries)[nextBoundary] < position) ++nextBoundary;
			return nextBoundary < boundaries->size() && (*boundaries)[nextBoundary] == position;
		};

		while (cursor < end) {
			const char* tokenStart = cursor;

			if (*cursor != '<') {
				cursor = findChar(cursor, end, '<');
				if (cursor == NULL) cursor = end;
				if (Write) {
					const char* c = tokenStart;
					while (c < cursor && isBlankOrLineBreak(*c)) ++c;
					if (c == cursor) {
						// whitespaces only: check if they could be ignored
						if (end - cursor >= 2) {
							char next = cursor[1];
							if (next == '/') {
								if (last != XmlTokenType::TagOpeningEnd) continue;
							}
							else if (next == '!') {
								if (end - cursor < 4 || cursor[2] != '[') continue;	// comment (or declaration: gives up later)
							}
							else if (next != '?') continue;
						}
						else if (cursor < end) return false;
					}
					last = XmlTokenType::Text;
					this->out.writeSource(tokenStart, cursor - tokenStart);
				}
				continue;
			}

			if (end - cursor < 3) return false;

			if (cursor[1] == '/') {
				if (!skipClosingTag()) return false;
				if (--level < lowest) lowest = level;
				if (Write) {
					this->updateIndentLevel(-1);
					if (!(last & (inlineTypes | XmlTokenType::TagOpeningEnd))) {
						this->writeEOL();
						this->writeIndentation();
					}
					this->out.writeSource(tokenStart, cursor - tokenStart);
				}
				last = XmlTokenType::TagClosingEnd;
				if (isBoundary()) break;
			}
			else if (cursor[1] == '!' || cursor[1] == '?') {
				const char* delimiter;
				size_t delimiterLength = 3;
				int type;
				if (cursor[1] == '?') {
					delimiter = "?>";
					delimiterLength = 2;
					type = XmlTokenType::Instruction;
				}
				else if (end - cursor >= 7 && !memcmp(cursor, "<!--", 4)) {
					delimiter = "-->";
					type = XmlTokenType::Comment;
				}
				else if (end - cursor >= 12 && !memcmp(cursor, "<![CDATA[", 9)) {
					delimiter = "]]>";
					type = XmlTokenType::CDATA;
				}
				else return false;

				// like the parser, search from the beginning of the token
				do {
					cursor = findChar(cursor, end, delimiter[0]);
					if (cursor == NULL || (size_t)(end - cursor) < delimiterLength) return false;
					++cursor;
				} while (memcmp(cursor, delimiter + 1, delimiterLength - 1));
				cursor += delimiterLength - 1;

				if (Write) {
					if (type == XmlTokenType::Comment && !(last & inlineTypes)) {
						this->writeEOL();
						this->writeIndentation();
					}
					this->out.writeSource(tokenStart, cursor - tokenStart);
				}
				last = type;
			}
			else {
				// opening tag
				++cursor;
				while (cursor < end && !nameEndChars.contains[(unsigned char)*cursor]) ++cursor;
				const size_t nameLength = cursor - tokenStart;
				if (nameLength < 2 || tokenStart[1] == '%') return false;

				if (Write && !(last & inlineTypes)) {
					this->writeEOL();
					this->writeIndentation();
				}

				const char* pending = tokenStart;	// what is not written yet
				for (size_t numAttr = 0; ; ++numAttr) {
					const char* blanks = cursor;
					while (cursor < end && isBlankOrLineBreak(*cursor)) ++cursor;
					if (cursor >= end) return false;

					const bool isTagEnd = (*cursor == '>' || *cursor == '/');
					if (Write && (isTagEnd ? cursor != blanks : (cursor - blanks != 1 || *blanks != ' ' || (this->params.indentAttributes && numAttr > 0)))) {
						// these whitespaces have to be changed
						this->out.writeSource(pending, blanks - pending);
						pending = cursor;
						if (!isTagEnd) {
							if (this->params.indentAttributes && numAttr > 0) {
								this->writeEOL();
								this->writeIndentation();
								this->out.fill(nameLength, ' ');
							}
							this->out << ' ';
						}
					}
					if (isTagEnd) break;

					// attribute name, equal, quoted value
					const char* attrName = cursor;
					while (cursor < end && !nameEndChars.contains[(unsigned char)*cursor]) ++cursor;
					if (cursor == attrName || end - cursor < 3 || cursor[0] != '=' || (cursor[1] != '"' && cursor[1] != '\'')) return false;
					cursor = findChar(cursor + 2, end, cursor[1]);
					if (cursor == NULL) return false;
					++cursor;
				}

				if (*cursor == '/') {
					if (end - cursor < 2 || cursor[1] != '>') return false;
					cursor += 2;
					if (Write) this->out.writeSource(pending, cursor - pending);
					last = XmlTokenType::TagSelfClosingEnd;
				}
				else if (this->params.autoCloseTags && end - cursor > 2 && cursor[1] == '<' && cursor[2] == '/') {
					if (Write) {
						this->out.writeSource(pending, cursor - pending);
						this->out.write("/>", 2);
					}
					++cursor;
					if (!skipClosingTag()) return false;
					last = XmlTokenType::TagSelfClosingEnd;
					if (isBoundary()) break;
				}
				else {
					++cursor;
					++level;
					if (Write) {
						this->out.writeSource(pending, cursor - pending);
						this->updateIndentLevel(1);
					}
					last = XmlTokenType::TagOpeningEnd;
				}
			}
		}

		if (boundaries != NULL) {
			boundary = (cursor < end ? nextBoundary : boundaries->size());
			levelChange = level;
			lowestLevel = lowest;
		}
		return true;
	}

	void XmlFormater::prettyPrintAnyText(size_t startLevel, XmlTokenType previousTokenType) {
		if (!this->params.indentOnly && !this->params.applySpacePreserve) {
			size_t boundary;
			ptrdiff_t levelChange, lowestLevel;
			this->levelCounter = startLevel;
			this->updateIndentLevel(0);
			if (this->prettyPrintSimpleText<true>(0, previousTokenType, NULL, boundary, levelChange, lowestLevel)) return;
			this->out.start(this->srcLength + this->srcLength / 4 + 16);	// restart from the beginning
		}
		this->prettyPrintText(startLevel, previousTokenType);
	}

	/*
	* Run given function on several threads, and wait for all of them. Exceptions are forwarded to caller.
	*/
	template <typename Worker>
	static void runParallel(size_t numThreads, Worker worker) {
		std::vector<std::future<void>> workers;	// their destructors wait for the end of threads
		for (size_t i = 1; i < numThreads; ++i) {
			workers.push_back(std::async(std::launch::async, worker));
		}
		worker();
		for (std::future<void>& w : workers) w.get();
	}

	/*
	* Lets the parts of a text, which are formated in any order, be written one after the other.
	*/
	class PartsPositions {
		std::mutex mutex;
		std::condition_variable changed;
		size_t nextPart = 0;
		size_t position = 0;
		bool cancelled = false;
	public:
		// wait for the length of all previous parts, and get the position of the given one
		size_t place(size_t part, size_t length) {
			std::unique_lock<std::mutex> lock(this->mutex);
			this->changed.wait(lock, [&]() { return this->nextPart == part || this->cancelled; });
			size_t res = this->position;
			this->position += length;
			++this->nextPart;
			lock.unlock();
			this->changed.notify_all();
			return res;
		}

		// don't let the other threads wait for a part which will never come
		void cancel() {
			{
				std::lock_guard<std::mutex> lock(this->mutex);
				this->cancelled = true;
			}
			this->changed.notify_all();
		}

		size_t totalLength() const { return this->position; }
	};

	void XmlFormater::format(void (XmlFormater::* formatText)(size_t, XmlTokenType)) {
		this->reset();
		this->parser->reset();

		size_t numThreads = std::thread::hardware_concurrency();

		// xml:space is inherited from parent elements, so the text can't be split when it is considered
		if (numThreads < 2 || this->srcLength < this->params.minParallelLength || this->params.applySpacePreserve) {
			this->out.start(this->srcLength + this->srcLength / 4 + 16);
			(this->*formatText)(0, XmlTokenType::Undefined);
			this->out.finish();
			return;
		}

		// 1. Choose places where the text could be split: after what looks like a closing tag
		// Small parts are better for the processor cache, and they balance the work between threads
		const size_t numParts = (std::max)(numThreads * 4, this->srcLength / (1024 * 1024));
		const char* end = this->srcText + this->srcLength;
		std::vector<size_t> starts(1, 0);
		for (size_t i = 1; i < numParts; ++i) {
			const char* cursor = this->srcText + (std::max)(starts.back(), this->srcLength / numParts * i);
			do {
				cursor = (const char*)memchr(cursor, '<', end - cursor);
			} while (cursor != NULL && ++cursor < end && *cursor != '/');
			if (cursor == NULL || cursor >= end) break;
			cursor = (const char*)memchr(cursor, '>', end - cursor);
			if (cursor == NULL || cursor + 1 >= end) break;
			starts.push_back(cursor + 1 - this->srcText);
		}

		// 2. Parse the parts, in order to know their indentation level and to detect wrong places
		// (for instance in a comment): they are the ones not reached by the parsing of previous parts
		struct Part {
			size_t next = 0;			// the part which follows this one
			ptrdiff_t levelChange = 0;
			ptrdiff_t lowestLevel = 0;
		};
		std::vector<Part> scans(starts.size());
		std::atomic<size_t> nextScan{ 0 };
		runParallel(numThreads, [&]() {
			for (size_t i = nextScan++; i < starts.size(); i = nextScan++) {
				Part part;
				if (!this->prettyPrintSimpleText<false>(starts[i], XmlTokenType::TagClosingEnd, &starts, part.next, part.levelChange, part.lowestLevel)) {
					XmlParser scanner(this->srcText, this->srcLength);
					scanner.readChars(starts[i]);
					part.next = scanner.scanUntilBoundary(starts, this->params.autoCloseTags, part.levelChange, part.lowestLevel);
				}
				scans[i] = part;
			}
		});

		std::vector<size_t> parts, levels;
		size_t level = 0;
		for (size_t i = 0; i < starts.size(); i = scans[i].next) {
			parts.push_back(i);
			levels.push_back(level);
			// the level never goes below 0 (see updateIndentLevel)
			level = (size_t)(std::max)((ptrdiff_t)level + scans[i].levelChange, scans[i].levelChange - scans[i].lowestLevel);
		}

		// 3. Format the parts. Each thread uses its own small buffer, then copies the result to its
		// final place. The total length is not known: when the estimation is too low (which is
		// unusual), all is done again with the right one.
		size_t capacity = this->srcLength + this->srcLength / 2;
		for (;;) {
			char* text = this->out.allocateText(capacity);
			PartsPositions positions;
			std::atomic<size_t> nextPart{ 0 };
			std::atomic<size_t> lineFeeds{ 0 };

			runParallel(numThreads, [&]() {
				try {
					XmlFormater formater("", 0, this->params);
					for (size_t i = nextPart++; i < parts.size(); i = nextPart++) {
						size_t from = starts[parts[i]];
						size_t to = (i + 1 < parts.size() ? starts[parts[i + 1]] : this->srcLength);
						formater.setText(this->srcText + from, to - from);
						(formater.*formatText)(levels[i], i == 0 ? XmlTokenType::Undefined : XmlTokenType::TagClosingEnd);

						size_t length;
						const char* result = formater.out.written(length);
						size_t position = positions.place(i, length);
						lineFeeds += std::count(result, result + length, '\n');
						if (position + length <= capacity) memcpy(text + position, result, length);
					}
				}
				catch (...) {
					positions.cancel();
					throw;
				}
			});

			if (positions.totalLength() <= capacity) {
				this->out.setTextLength(positions.totalLength(), lineFeeds);
				break;
			}
			capacity = positions.totalLength();
		}
	}

	void XmlFormater::setText(const char* data, size_t length) {
		delete this->parser;
		this->parser = NULL;
		this->parser = new XmlParser(data, length);
		this->srcText = data;
		this->srcLength = length;
		this->out.start(length + length / 4 + 16);
	}

	XmlOutput* XmlFormater::linearize() {
		this->format(&XmlFormater::linearizeText);
		return &(this->out);
	}

	XmlOutput* XmlFormater::prettyPrint() {
		// the indentOnly mode forces the indentAttributes
		if (this->params.indentOnly) {
			this->params.indentAttributes = true;
		}

		this->format(&XmlFormater::prettyPrintAnyText);
		return &(this->out);
	}

	void XmlFormater::linearizeText(size_t, XmlTokenType previousTokenType) {

		XmlToken token = { XmlTokenType::Undefined }, nexttoken;
		XmlTokenType lastAppliedTokenType = previousTokenType;
		bool applyAutoclose = false;

		while ((token = this->parser->parseNext()).type != XmlTokenType::EndOfFile) {
			switch (token.type) {
				case XmlTokenType::LineBreak: {
					break;
				}
				case XmlTokenType::Whitespace: {
					if (this->params.applySpacePreserve && this->parser->isSpacePreserve()) {
						lastAppliedTokenType = XmlTokenType::Whitespace;
						this->out.writeSource(token.chars, token.size);
					}
					else if (token.context.inOpeningTag) {
						lastAppliedTokenType = XmlTokenType::Whitespace;
						this->out << ' ';
					}
					break;
				}
				case XmlTokenType::Text: {
					if (this->params.applySpacePreserve && this->parser->isSpacePreserve()) {	// whitespace only text nodes must be conserved due to xml:space="preserve"
						lastAppliedTokenType = XmlTokenType::Text;
						this->out.writeSource(token.chars, token.size);
					}
					else {
						const char* trimmed = token.chars;
						size_t trimmedSize = token.size;
						trimView(trimmed, trimmedSize, true);
						if (this->params.ensureConformity) {
							nexttoken = this->parser->getNextToken();
							if (trimmedSize > 0 ||
								((nexttoken.type != XmlTokenType::TagOpening &&
									nexttoken.type != XmlTokenType::Comment &&
									nexttoken.type != XmlTokenType::DeclarationBeg) &&
									(nexttoken.type != XmlTokenType::TagClosing || lastAppliedTokenType == XmlTokenType::TagOpeningEnd))) {
								lastAppliedTokenType = XmlTokenType::Text;
								this->out.writeSource(token.chars, token.size);
							}
						}
						else {
							lastAppliedTokenType = XmlTokenType::Text;
							this->out.writeSource(trimmed, trimmedSize);
						}
					}
					break;
				}
				case XmlTokenType::TagOpeningEnd: {
					if (this->params.ensureConformity) {
						nexttoken = this->parser->getNextToken();
					}
					else {
						nexttoken = this->parser->getNextStructureToken();
					}
					if (this->params.autoCloseTags &&
						nexttoken.type == XmlTokenType::TagClosing) {
						lastAppliedTokenType = XmlTokenType::TagSelfClosingEnd;
						this->out << "/>";
						applyAutoclose = true;
					}
					else {
						lastAppliedTokenType = XmlTokenType::TagOpeningEnd;
						this->out.writeSource(token.chars, token.size);
						applyAutoclose = false;
					}
					break;
				}
				case XmlTokenType::TagClosing: {	// </ns:sample
					if (!applyAutoclose) {
						lastAppliedTokenType = XmlTokenType::TagClosing;
						this->out.writeSource(token.chars, token.size);
					}
					break;
				}
				case XmlTokenType::TagClosingEnd: {
					if (!applyAutoclose) {
						lastAppliedTokenType = XmlTokenType::TagClosingEnd;
						this->out.writeSource(token.chars, token.size);
					}
					applyAutoclose = false;
					break;
				}
				case XmlTokenType::TagSelfClosingEnd: {
					lastAppliedTokenType = XmlTokenType::TagSelfClosingEnd;
					this->out.writeSource(token.chars, token.size);
					applyAutoclose = false;
					break;
				}
				case XmlTokenType::TagOpening:
				case XmlTokenType::AttrName:
				case XmlTokenType::Comment:
				case XmlTokenType::CDATA:
				case XmlTokenType::DeclarationBeg:
				case XmlTokenType::DeclarationEnd:
				case XmlTokenType::AttrValue:
				case XmlTokenType::Instruction:
				case XmlTokenType::Equal:
				case XmlTokenType::Undefined:
				default: {
					lastAppliedTokenType = token.type;
					this->out.writeSource(token.chars, token.size);
					break;
				}
			}
		}
	}

	void XmlFormater::prettyPrintText(size_t startLevel, XmlTokenType previousTokenType) {
		this->levelCounter = startLevel;
		this->updateIndentLevel(0);

		XmlToken token = { XmlTokenType::Undefined }, nexttoken;
		XmlTokenType lastAppliedTokenType = previousTokenType;
		bool lastTextHasLineBreaks = false;
		bool applyAutoclose = false;
		size_t numAttr = 0;
		size_t currTagNameLength = 0;

		while ((token = this->parser->parseNext()).type != XmlTokenType::EndOfFile) {
			switch (token.type) {
				case XmlTokenType::TagOpening: {	// <ns:sample
					currTagNameLength = token.size;
					if (this->params.indentOnly) {
						if (lastTextHasLineBreaks) {
							this->writeIndentation();
						}
					}
					else if (!(lastAppliedTokenType & (XmlTokenType::Text | XmlTokenType::CDATA | XmlTokenType::Undefined))) {
						this->writeEOL();
						this->writeIndentation();
					}
					lastAppliedTokenType = XmlTokenType::TagOpening;
					this->out.writeSource(token.chars, token.size);
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::TagOpeningEnd: {
					numAttr = 0;
					nexttoken = this->parser->getNextToken();
					if (this->params.autoCloseTags && nexttoken.type == XmlTokenType::TagClosing) {
						lastAppliedTokenType = XmlTokenType::TagSelfClosingEnd;
						this->out << "/>";
						applyAutoclose = true;
					}
					else {
						lastAppliedTokenType = XmlTokenType::TagOpeningEnd;
						this->out.writeSource(token.chars, token.size);
						this->updateIndentLevel(1);
						applyAutoclose = false;
					}
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::TagClosing: {	// </ns:sample
					if (!applyAutoclose) {
						this->updateIndentLevel(-1);
						if (this->params.indentOnly) {
							if (lastTextHasLineBreaks) {
								this->writeIndentation();
							}
						}
						else if (!(lastAppliedTokenType & (XmlTokenType::Text | XmlTokenType::CDATA | XmlTokenType::TagOpeningEnd | XmlTokenType::Undefined))) {
							this->writeEOL();
							this->writeIndentation();
						}
						lastAppliedTokenType = XmlTokenType::TagClosing;
						this->out.writeSource(token.chars, token.size);
					}
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::TagClosingEnd: {
					if (!applyAutoclose) {
						lastAppliedTokenType = XmlTokenType::TagClosingEnd;
						this->out.writeSource(token.chars, token.size);
					}
					applyAutoclose = false;
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::TagSelfClosingEnd: {
					numAttr = 0; 
					lastAppliedTokenType = XmlTokenType::TagSelfClosingEnd;
					this->out.writeSource(token.chars, token.size);
					applyAutoclose = false;
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::AttrName: {
					if (this->params.indentAttributes && numAttr > 0) {
						if (!this->params.indentOnly) {
							this->writeEOL();
						}
						if (!this->params.indentOnly || lastTextHasLineBreaks) {
							this->writeIndentation();
							this->out.fill(currTagNameLength, ' ');
						}
					}
					++numAttr;
					this->out.writeSpaceBefore(token.chars);
					lastAppliedTokenType = XmlTokenType::AttrName;
					this->out.writeSource(token.chars, token.size);
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::Text: {
					if (this->params.applySpacePreserve && this->parser->isSpacePreserve()) {
						lastAppliedTokenType = XmlTokenType::Text;
						this->out.writeSource(token.chars, token.size);
					}
					else {
						// check if text could be ignored
						const XmlToken& nexttoken = this->parser->getNextToken();
						const char* trimmed = token.chars;
						size_t trimmedSize = token.size;
						trimView(trimmed, trimmedSize, !this->params.indentOnly);

						if (trimmedSize > 0 ||
							((!(nexttoken.type & (XmlTokenType::TagOpening | XmlTokenType::Comment | XmlTokenType::DeclarationBeg))) &&
								(nexttoken.type != XmlTokenType::TagClosing || lastAppliedTokenType == XmlTokenType::TagOpeningEnd))) {
							lastAppliedTokenType = XmlTokenType::Text;
							if (this->params.indentOnly) {
								this->out.writeSource(trimmed, trimmedSize);
								lastTextHasLineBreaks = (memchr(trimmed, '\n', trimmedSize) != NULL || memchr(trimmed, '\r', trimmedSize) != NULL);
							}
							else {
								this->out.writeSource(token.chars, token.size);
							}
						}
					}
					break;
				}
				case XmlTokenType::LineBreak: {
					if (this->params.applySpacePreserve && this->parser->isSpacePreserve()) {
						lastAppliedTokenType = XmlTokenType::LineBreak;
						this->out.writeSource(token.chars, token.size);
					}
					else if (this->params.indentOnly) {
						lastAppliedTokenType = XmlTokenType::LineBreak;
						this->out.writeSource(token.chars, token.size);
						lastTextHasLineBreaks = true;
					}
					break;
				}
				case XmlTokenType::DeclarationBeg:
				case XmlTokenType::DeclarationSelfClosing: {
					// <!...[
					if (this->params.indentOnly) {
						if (lastTextHasLineBreaks) {
							this->writeIndentation();
						}
					}
					else if (!(lastAppliedTokenType & (XmlTokenType::Text | XmlTokenType::CDATA | XmlTokenType::Undefined))) {
						this->writeEOL();
						this->writeIndentation();
					}
					lastAppliedTokenType = token.type;
					this->out.writeSource(token.chars, token.size);
					if (token.type == XmlTokenType::DeclarationBeg) {
						this->updateIndentLevel(1);
					}
					break;
				}
				case XmlTokenType::DeclarationEnd: {
					// > or ]>
					this->updateIndentLevel(-1);
					if (token.chars[0] == ']') {
						if (!this->params.indentOnly) {
							this->writeEOL();
						}
						this->writeIndentation();
					}
					lastAppliedTokenType = XmlTokenType::DeclarationEnd;
					this->out.writeSource(token.chars, token.size);
					break;
				}
				case XmlTokenType::Comment: {
					if (this->params.indentOnly) {
						if (lastTextHasLineBreaks) {
							this->writeIndentation();
						}
					}
					else if (!(lastAppliedTokenType & (XmlTokenType::Text | XmlTokenType::CDATA | XmlTokenType::Undefined))) {
						this->writeEOL();
						this->writeIndentation();
					}
					lastAppliedTokenType = XmlTokenType::Comment;
					this->out.writeSource(token.chars, token.size);
					lastTextHasLineBreaks = false;
					break;
				}
				case XmlTokenType::Whitespace: {
					if (this->params.applySpacePreserve && this->parser->isSpacePreserve()) {
						lastAppliedTokenType = XmlTokenType::Whitespace;
						this->out.writeSource(token.chars, token.size);
					}
					break;
				}
				case XmlTokenType::CDATA:
				case XmlTokenType::AttrValue:
				case XmlTokenType::Instruction:
				case XmlTokenType::Equal:
				case XmlTokenType::EndOfFile:
				case XmlTokenType::Undefined:
				default: {
					lastAppliedTokenType = token.type;
					this->out.writeSource(token.chars, token.size);
					lastTextHasLineBreaks = false;
					break;
				}
			}
		}
	}

	XmlOutput* XmlFormater::currentPath(size_t position, int xpathMode) {
		this->reset();
		this->parser->reset();

		// for performance optimization, all identity attributes are lowercased

		for (std::vector<std::string>::iterator it = this->params.identityAttribues.begin(); it != this->params.identityAttribues.end(); ++it) {
			*it = to_lowercase(*it);
		}

		XmlToken token = undefinedToken;
		std::vector<XmlFormaterXPathEntry> vPath;
		bool keep_attr_value = false;
		
		// count elements of every depth layer in a map
		std::vector<std::map<std::string, size_t>> depthElementMap;

		while ((token = this->parser->parseNext()).type != XmlTokenType::EndOfFile) {
			if (token.pos >= position) {
				// cursor position reached, let's stop the loops
				break;
			}

			switch (token.type) {
				case XmlTokenType::TagOpening: {
					std::string nodename = std::string(token.chars + 1, token.size - 1);
					XmlFormaterXPathEntry pathElement;
					pathElement.name = nodename;
					pathElement.position = 0;

					if ((xpathMode & XPATH_MODE_WITHNODEINDEX) != 0) {
						std::map<std::string, size_t> depthMap;
						// Push a new map for the new layer onto the depthElementMap
						depthElementMap.push_back(depthMap);
						size_t dem = depthElementMap.size();

						if (dem > 1) {
							// increase amount of elements at current depth
							pathElement.position = ++(depthElementMap.at(dem - 2)[nodename]);
						}
					}

					vPath.push_back(pathElement);
					keep_attr_value = false;
					break;
				}
				case XmlTokenType::TagClosingEnd: {
					if (!vPath.empty()) vPath.pop_back();
					if ((xpathMode & XPATH_MODE_WITHNODEINDEX) != 0 && !depthElementMap.empty()) {
						depthElementMap.pop_back();
					}
					keep_attr_value = false;
					break;
				}
				case XmlTokenType::TagSelfClosingEnd: {
					if ((xpathMode & XPATH_MODE_WITHNODEINDEX) != 0 && !depthElementMap.empty()) {
						depthElementMap.pop_back();
					}
					if (!vPath.empty()) vPath.pop_back();
					keep_attr_value = false;
					break;
				}
				case XmlTokenType::AttrName: {
					std::string attr(token.chars, token.size);
					if ((xpathMode & XPATH_MODE_KEEPIDATTRIBUTE) != 0 && isIdentAttribute(attr)) {
						// we must check if attribute is "id"; if true, we must rewrite the
						// tag name and add the value of @id attribute
						keep_attr_value = true;
					}
					vPath.back().attr = attr;
					break;
				}
				case XmlTokenType::AttrValue: {
					if (keep_attr_value && vPath.size() >= 2) {
						if (this->params.dumpIdAttributesName) {
							vPath.back().attributes.push_back({ vPath.back().attr, std::string(token.chars, token.size) });
						}
						else {
							vPath.back().attributes.push_back({ vPath.back().attr, std::string(token.chars+1, token.size-2) });
						}
					}
					keep_attr_value = false;
					break;
				}
				case XmlTokenType::TagOpeningEnd: {
					keep_attr_value = false;
					vPath.back().attr = "";
					break;
				}
				case XmlTokenType::DeclarationBeg:
				case XmlTokenType::DeclarationEnd: {
					// declarations might corrupt the vPath construction
					vPath.clear();
					keep_attr_value = false;
					break;
				}
				case XmlTokenType::LineBreak:
				case XmlTokenType::Whitespace:
				case XmlTokenType::Text:
				case XmlTokenType::TagClosing:
				case XmlTokenType::Comment:
				case XmlTokenType::CDATA:
				case XmlTokenType::Instruction:
				case XmlTokenType::Equal:
				case XmlTokenType::Undefined:
				default: {
					break;
				}
			}
		}

		size_t size = vPath.size();
		for (size_t i = 0; i < size; ++i) {
			this->out << "/";
			XmlFormaterXPathEntry tmp = vPath.at(i);
			std::string::size_type p = tmp.name.find(':');

			if ((xpathMode & XPATH_MODE_WITHNAMESPACE) == 0 && p != std::string::npos) {
				this->out << tmp.name.substr(p + 1);
			}
			else {
				this->out << tmp.name; 
			}

			std::stringstream out_attr;

			if ((xpathMode & XPATH_MODE_KEEPIDATTRIBUTE) != 0 && tmp.attributes.size() > 0) {
				for (std::size_t i = 0; i < tmp.attributes.size(); ++i) {
					XmlFormaterKeyValType attr = tmp.attributes[i];
					if (!attr.val.empty()) {	// only ident attributes have a value
						p = attr.key.find(":");
						std::string key = attr.key;
						if (p != std::string::npos) {
							key = attr.key.substr(p + 1);
						}
						if (this->params.dumpIdAttributesName) {
							if (i > 0) out_attr << " ";
							out_attr << key << "=" << attr.val;
						}
						else {
							if (i > 0) out_attr << " | ";
							out_attr << attr.val;
						}
					}
				}
			}

			if (!out_attr.str().empty()) {
				this->out << "[" << out_attr.str() << "]";
				out_attr.clear();
			}
			else if ((xpathMode & XPATH_MODE_WITHNODEINDEX) != 0 && tmp.position > 0) {
				this->out << "[" << tmp.position << "]";
			}

			if (!tmp.attr.empty()) {
				p = tmp.attr.find(":");
				if ((xpathMode & XPATH_MODE_WITHNAMESPACE) == 0 && p != std::string::npos) {
					this->out << "/@" << tmp.attr.substr(p + 1);
				}
				else {
					this->out << "/@" << tmp.attr;
				}
			}
		}

		this->out.finish();
		return &(this->out);
	}

	void XmlFormater::writeEOL() {
		this->out << this->params.eolChars;
	}

	void XmlFormater::writeIndentation() {
		size_t size = this->indentLevel * this->params.indentChars.length();
		while (this->indentation.length() < size) {
			this->indentation += this->params.indentChars;
		}
		this->out.write(this->indentation.data(), size);
	}

	void XmlFormater::updateIndentLevel(int change) {
		if (change > 0) {
			++this->levelCounter;
		}
		else if (change < 0) {
			if (this->levelCounter > 0) {
				--this->levelCounter;
			}
			else {
				this->levelCounter = 0;
			}
		}

		this->indentLevel = this->levelCounter;
		if (this->params.maxIndentLevel > 0 && this->indentLevel > this->params.maxIndentLevel) {
			this->indentLevel = this->params.maxIndentLevel;
		}
	}

	XmlFormaterParamsType XmlFormater::getDefaultParams() {
		XmlFormaterParamsType params;
		params.indentChars = "  ";
		params.eolChars = "\n";
		params.maxIndentLevel = 255;
		params.ensureConformity = true;
		params.autoCloseTags = false;
		params.indentAttributes = false;
		params.indentOnly = false;
		params.applySpacePreserve = false;
		params.dumpIdAttributesName = true;
		return params;
	}
}