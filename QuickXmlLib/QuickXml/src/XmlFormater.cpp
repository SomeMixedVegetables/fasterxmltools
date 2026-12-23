#include <algorithm>
#include <atomic>
#include <cstring>
#include <future>
#include <thread>
#include "XmlFormater.h"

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
	* Run task(0) .. task(count - 1) on several threads. Exceptions are forwarded to caller.
	*/
	template <typename Task>
	static void runParallel(size_t numThreads, size_t count, Task task) {
		std::atomic<size_t> next{ 0 };
		auto worker = [&]() {
			for (size_t i = next++; i < count; i = next++) task(i);
		};

		std::vector<std::future<void>> workers;	// their destructors wait for the end of threads
		for (size_t i = 1; i < numThreads && i < count; ++i) {
			workers.push_back(std::async(std::launch::async, worker));
		}
		worker();
		for (std::future<void>& w : workers) w.get();
	}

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
		const size_t numParts = numThreads * 4;	// small parts, in order to balance the work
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
		runParallel(numThreads, starts.size(), [&](size_t i) {
			XmlParser scanner(this->srcText, this->srcLength);
			scanner.readChars(starts[i]);
			scans[i].next = scanner.scanUntilBoundary(starts, this->params.autoCloseTags, scans[i].levelChange, scans[i].lowestLevel);
		});

		std::vector<size_t> parts, levels;
		size_t level = 0;
		for (size_t i = 0; i < starts.size(); i = scans[i].next) {
			parts.push_back(i);
			levels.push_back(level);
			// the level never goes below 0 (see updateIndentLevel)
			level = (size_t)(std::max)((ptrdiff_t)level + scans[i].levelChange, scans[i].levelChange - scans[i].lowestLevel);
		}

		// 3. Format the parts
		std::vector<std::string> outputs(parts.size());
		runParallel(numThreads, parts.size(), [&](size_t i) {
			size_t from = starts[parts[i]];
			size_t to = (i + 1 < parts.size() ? starts[parts[i + 1]] : this->srcLength);
			XmlFormater formater(this->srcText + from, to - from, this->params);
			formater.out.start((to - from) + (to - from) / 4 + 16);
			(formater.*formatText)(levels[i], i == 0 ? XmlTokenType::Undefined : XmlTokenType::TagClosingEnd);
			formater.out.finish();
			outputs[i] = formater.out.takeText();
		});

		// 4. Join them
		std::vector<size_t> positions;
		size_t length = 0;
		for (const std::string& output : outputs) {
			positions.push_back(length);
			length += output.length();
		}
		char* text = this->out.allocateText(length);
		runParallel(numThreads, outputs.size(), [&](size_t i) {
			memcpy(text + positions[i], outputs[i].data(), outputs[i].length());
			std::string().swap(outputs[i]);
		});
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

		this->format(&XmlFormater::prettyPrintText);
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