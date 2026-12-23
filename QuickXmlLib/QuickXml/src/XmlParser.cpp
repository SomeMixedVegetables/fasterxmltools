#include <algorithm>
#include <cstring>
#include "XmlParser.h"

namespace QuickXml {
	// Sets of delimiters are small and known, so they are described with a lookup table
	// built once. This is much cheaper than strpbrk/strspn, which rebuild their own
	// table on every single call.
	struct CharSet {
		bool contains[256] = { false };
		explicit CharSet(const char* characters) {
			for (; *characters; ++characters) {
				contains[(unsigned char)*characters] = true;
			}
		}
	};

	static const CharSet blankChars(" \t");
	static const CharSet lineBreakChars("\r\n");
	static const CharSet tagNameEndChars(" />\t\r\n");
	static const CharSet closingTagEndChars("> \r\n");
	static const CharSet attrNameEndChars("= /\t\r\n");
	static const CharSet wordEndChars(" \t\r\n=\"'<>");
	static const CharSet declarationChars("[>\"'");

	// Find a delimiter in [cursor .. end[; returns NULL when there is none
	static const char* findDelimiter(const char* cursor, const char* end, const char* delimiter) {
		size_t length = strlen(delimiter);
		while ((size_t)(end - cursor) >= length) {
			cursor = (const char*)memchr(cursor, delimiter[0], (end - cursor) - length + 1);
			if (cursor == NULL) return NULL;
			if (!memcmp(cursor, delimiter, length)) return cursor;
			++cursor;
		}
		return NULL;
	}

	XmlParser::XmlParser(const char* data, size_t length) {
		this->srcText = data;
		this->srcLength = length;

		this->reset();
	}

	XmlParser::~XmlParser() {
		this->srcText = NULL;
	}

	void XmlParser::reset() {
		this->hasAttrName = false;
		this->expectAttrValue = false;
		this->currpos = 0;
		this->buffer.clear();
		while (!this->preserveSpace.empty()) this->preserveSpace.pop();

		this->currcontext = { false, false, 0 };

		this->tokens[0] = { XmlTokenType::Undefined, 0, NULL, 0, this->currcontext };
		this->prevtoken = &this->tokens[0];
		this->tokens[1] = { XmlTokenType::Undefined, 0, NULL, 0, this->currcontext };
		this->currtoken = &this->tokens[1];
		this->tokens[2] = { XmlTokenType::Undefined, 0, NULL, 0, this->currcontext };
		this->nexttoken = &this->tokens[2];
	}

	bool XmlParser::isSpacePreserve() {
		if (this->currtoken->context.inOpeningTag || this->currtoken->context.inClosingTag) return false;
		if (this->preserveSpace.empty()) return false;
		return this->preserveSpace.top();
	}

	XmlToken XmlParser::getNextStructureToken() {
		// @fixme Should we consider whitespace and linebreaks has structure token in opening tag ?
		if (!(this->nexttoken->type & (XmlTokenType::Whitespace | XmlTokenType::LineBreak | XmlTokenType::Text))) {
			return *this->nexttoken;
		}
		else {
			// let's search in the buffered list
			for (std::list<XmlToken>::iterator it = this->buffer.begin(); it != this->buffer.end(); ++it) {
				if (!((*it).type & (XmlTokenType::Whitespace |XmlTokenType::LineBreak | XmlTokenType::Text))) {
					return (*it);
				}
			}

			// can't find a structure token in the buffered list, let's fetch next tokens
			XmlToken res;
			do {
				res = this->fetchToken();
				this->buffer.push_back(res);

				if (!(res.type & (XmlTokenType::Whitespace | XmlTokenType::LineBreak | XmlTokenType::Text))) {
					return res;
				}
			} while (res.type != XmlTokenType::EndOfFile);

			return { XmlTokenType::Undefined, NULL, 0, this->currpos, this->currcontext };
		}
	}

	void XmlParser::shiftTokens() {
		XmlToken* recycled = this->prevtoken;
		this->prevtoken = this->currtoken;
		this->currtoken = this->nexttoken;
		this->nexttoken = recycled;
	}

	const XmlToken& XmlParser::parseNext() {
		if (this->buffer.empty()) {
			do {
				this->shiftTokens();
				*this->nexttoken = this->fetchToken();
			} while (this->currtoken->type == XmlTokenType::Undefined);
		}
		else {
			this->shiftTokens();
			*this->nexttoken = this->buffer.front();
			this->buffer.pop_front();
		}

		return *this->currtoken;
	}

	size_t XmlParser::scanUntilBoundary(const std::vector<size_t>& boundaries, bool autoCloseTags, ptrdiff_t& levelChange, ptrdiff_t& lowestLevel) {
		size_t boundary = std::upper_bound(boundaries.begin(), boundaries.end(), this->currpos) - boundaries.begin();
		bool afterOpeningEnd = false;	// previous token was TagOpeningEnd
		bool applyAutoclose = false;	// same meaning as in XmlFormater::prettyPrint
		bool ignoredClosing = false;	// the formater ignores the closing tag, although it does not follow the auto closed one
		bool pendingAttributes = false;	// an unterminated tag has attributes; the formater still counts them
		ptrdiff_t level = 0, lowest = 0;

		for (;;) {
			XmlToken token = this->fetchToken();

			if (token.type == XmlTokenType::TagClosing) {
				ignoredClosing = (applyAutoclose && !afterOpeningEnd);
			}

			if (afterOpeningEnd) {
				afterOpeningEnd = false;
				applyAutoclose = (autoCloseTags && token.type == XmlTokenType::TagClosing);
				if (!applyAutoclose) ++level;
			}

			switch (token.type) {
				case XmlTokenType::TagOpeningEnd: {
					afterOpeningEnd = true;
					pendingAttributes = false;
					break;
				}
				case XmlTokenType::TagSelfClosingEnd: {
					applyAutoclose = false;
					pendingAttributes = false;
					break;
				}
				case XmlTokenType::AttrName: {
					pendingAttributes = true;
					break;
				}
				case XmlTokenType::TagClosing: {
					if (!applyAutoclose && --level < lowest) lowest = level;
					break;
				}
				case XmlTokenType::DeclarationBeg: {
					++level;
					break;
				}
				case XmlTokenType::DeclarationEnd: {
					if (--level < lowest) lowest = level;
					break;
				}
				case XmlTokenType::TagClosingEnd: {
					applyAutoclose = false;
					while (boundary < boundaries.size() && boundaries[boundary] < this->currpos) ++boundary;
					if (boundary < boundaries.size() && boundaries[boundary] == this->currpos && !this->expectAttrValue && !pendingAttributes && !ignoredClosing) {
						levelChange = level;
						lowestLevel = lowest;
						return boundary;
					}
					break;
				}
				case XmlTokenType::EndOfFile: {
					levelChange = level;
					lowestLevel = lowest;
					return boundaries.size();
				}
				default: {
					break;
				}
			}
		}
	}

	XmlToken XmlParser::parseUntil(XmlTokensType type) {
		type |= XmlTokenType::EndOfFile;	// let's avoid infinite loop
		do {
			this->parseNext();
		} while (!(this->currtoken->type & type));

		return *this->currtoken;
	}

	XmlToken XmlParser::fetchToken() {
		char currentchar;

		const char* cursor = this->srcText + this->currpos;
		const char* startpos = this->srcText + this->currpos;
		size_t currpos_bak;

		if (this->currpos >= this->srcLength) {
			return { XmlTokenType::EndOfFile,
					 this->srcLength,
				     this->srcText + this->srcLength,
				     0,
					 this->currcontext };
		}

		while (this->currpos < this->srcLength) {
			currentchar = cursor[0];
			currpos_bak = this->currpos;
			if (currentchar == '<') {
				// @todo : prevent reading outside chars buffer
				if (cursor[1] == '?') {
					// <?xml ...?>
					// let's leave it untouched
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = false;
					return { XmlTokenType::Instruction,
							 this->currpos,
							 startpos,
						     this->readUntil("?>", 0, true),
							 this->currcontext };
				}
				else if (cursor[1] == '%') {
					// not really xml, but for jsp compatibility
					// let's leave it untouched
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = false;
					return { XmlTokenType::Instruction,
							 this->currpos,
							 startpos,
							 this->readUntil("%>", 0, true),
							 this->currcontext };
				}
				else if (cursor[1] == '!' && cursor[2] == '-' && cursor[3] == '-') {
					// <!--
					// let's leave it untouched
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = false;
					return { XmlTokenType::Comment,
							 this->currpos,
							 startpos,
							 this->readUntil("-->", 0, true),
							 this->currcontext };
				}
				else if (cursor[1] == '!' && cursor[2] == '[' && cursor[3] == 'C' && cursor[4] == 'D' &&
					cursor[5] == 'A' && cursor[6] == 'T' && cursor[7] == 'A' && cursor[8] == '[') {
					// <![CDATA[
					// let's leave it untouched
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = false;
					return { XmlTokenType::CDATA,
							 this->currpos,
							 startpos,
							 this->readUntil("]]>", 0, true),
							 this->currcontext };
				}
				else if (cursor[1] == '!') {
					// <!  for instance "<![INCLUDE or <!DOCTYPE
					// some other declaration
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = false;
					this->currcontext.declarationObjects++;

					/*
					// do not parse declarations at all
					XmlToken token = { XmlTokenType::Declaration,
									   this->currpos,
									   startpos,
									   this->readUntil(">", 0, false, "<") };
					cursor = this->srcText + this->currpos;
					return token;
					*/

					// parse declarations
					// we must decide if we have a DeclarationBeg or DeclarationSelfClosing
					size_t ncharsread = this->readDeclaration();
					cursor = this->srcText + this->currpos - 1;
					XmlTokenType tokentype = (cursor[0] == '>' ? XmlTokenType::DeclarationSelfClosing : XmlTokenType::DeclarationBeg);
					if (tokentype == XmlTokenType::DeclarationSelfClosing) this->currcontext.declarationObjects--;

					XmlToken token = { tokentype,
									   currpos_bak,
					                   startpos,
									   ncharsread,
							           this->currcontext };
					/*if (cursor[0] == '[') {
						this->readChars(1);
						token.size++;
					}*/
					return token;
				}
				else if (cursor[1] == '/') {
					// </ns:sample
					this->currcontext.inOpeningTag = false;
					this->currcontext.inClosingTag = true;
					if (!this->preserveSpace.empty()) {
						this->preserveSpace.pop();
					}
					return { XmlTokenType::TagClosing,
							 this->currpos,
							 startpos,
							 this->readUntilFirstOf(closingTagEndChars),
							 this->currcontext };
				}
				else {
					// parsing tag name like "<sample" or "<ns:sample"
					this->currcontext.inOpeningTag = true;
					this->currcontext.inClosingTag = false;
					if (this->preserveSpace.empty()) {
						this->preserveSpace.push(false);
					}
					else {
						this->preserveSpace.push(this->preserveSpace.top());
					}
					return { XmlTokenType::TagOpening,
							 this->currpos,
							 startpos,
							 this->readUntilFirstOf(tagNameEndChars),
							 this->currcontext };
				}
				break;
			}
			else if (this->currcontext.declarationObjects > 0) {
				if (currentchar == ']' && cursor[1] == '>') {
					if (this->currcontext.declarationObjects > 0) {
						this->currcontext.declarationObjects--;
					}
					return { XmlTokenType::DeclarationEnd,
							 this->currpos,
							 startpos,
							 this->readChars(2),
							 this->currcontext };
				}
				else if (currentchar == '>') {
					if (this->currcontext.declarationObjects > 0) {
						this->currcontext.declarationObjects--;
					}
					return { XmlTokenType::DeclarationEnd,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
				else if (currentchar == ' ' || currentchar == '\t') {
					return { XmlTokenType::Whitespace,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(blankChars),
							 this->currcontext };
				}
				else if (currentchar == '\r' || currentchar == '\n') {
					return { XmlTokenType::LineBreak,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(lineBreakChars),
							 this->currcontext };
				}
				else {
					return { XmlTokenType::Undefined,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
			}
			else if (this->currcontext.inClosingTag) {
				this->hasAttrName = false;
				// parsing closing tag content
				if (currentchar == '>') {
					this->currcontext.inClosingTag = false;
					return { XmlTokenType::TagClosingEnd,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
				else if (currentchar == ' ' || currentchar == '\t') {
					return { XmlTokenType::Whitespace,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(blankChars),
							 this->currcontext };
				}
				else if (currentchar == '\r' || currentchar == '\n') {
					return { XmlTokenType::LineBreak,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(lineBreakChars),
							 this->currcontext };
				}
				else {
					return { XmlTokenType::Undefined,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
			}
			else if (this->currcontext.inOpeningTag) {
				// parse opening tag content
				if (currentchar == '>') {
					this->hasAttrName = false;
					this->currcontext.inOpeningTag = false;
					return { XmlTokenType::TagOpeningEnd,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
				else if (currentchar == ' ' || currentchar == '\t') {
					return { XmlTokenType::Whitespace,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(blankChars),
							 this->currcontext };
				}
				else if (currentchar == '\r' || currentchar == '\n') {
					return { XmlTokenType::LineBreak,
							 this->currpos,
							 startpos,
							 this->readUntilFirstNotOf(lineBreakChars),
							 this->currcontext };
				}
				else if (currentchar == '/') {
					if (cursor[1] == '>') {
						this->hasAttrName = false;
						this->currcontext.inOpeningTag = false;
						return { XmlTokenType::TagSelfClosingEnd,
								 this->currpos,
								 startpos,
								 this->readChars(2),
							     this->currcontext };
					}
					else {
						return { XmlTokenType::Undefined,
								 this->currpos,
								 startpos,
								 this->readChars(1),
							     this->currcontext };
					}
				}
				else if (currentchar == '=') {
					this->expectAttrValue = true;
					return { XmlTokenType::Equal,
							 this->currpos,
							 startpos,
							 this->readChars(1),
							 this->currcontext };
				}
				else if (this->hasAttrName) {
					this->hasAttrName = false;
					if (this->expectAttrValue || currentchar == '"' || currentchar == '\'') {
						// standard value, delimited with " or '
						this->expectAttrValue = false;
						XmlToken tmp;
						if (currentchar == '"' || currentchar == '\'') {
							// normal case, let's skip the quoted/apostrophed attribute value
							tmp = { XmlTokenType::AttrValue,
								    this->currpos,
								    startpos,
								    this->readUntilChar(currentchar, 1, true),
							        this->currcontext }; // skip actual delimiter + parse content
						}
						else {
							// we have some unexpected chars between the = and the attribute value
							// let's read next word of string
							tmp = { XmlTokenType::AttrValue,
								    this->currpos,
								    startpos,
								    this->readNextWord(true),
							        this->currcontext };
						}

						if (!this->preserveSpace.empty() && !strncmp(this->attrnametoken.chars, "xml:space", this->attrnametoken.size)) {
							if (!strncmp(tmp.chars + 1, "preserve", tmp.size - 2)) {
								this->preserveSpace.pop();	// replace the actual stack top
								this->preserveSpace.push(true);
							} else if (!strncmp(tmp.chars + 1, "default", tmp.size - 2)) {
								this->preserveSpace.pop();	// replace the actual stack top
								this->preserveSpace.push(false);
							}
						}

						return tmp;
					}
					else {
						// attribute with no value
						this->hasAttrName = true;
						XmlToken tmp = { XmlTokenType::AttrName,
							             this->currpos,
							             startpos,
							             this->readUntilFirstOf(attrNameEndChars),
							             this->currcontext };
						this->attrnametoken = tmp;
						return tmp;
					}
				}
				else {
					this->hasAttrName = true;
					XmlToken tmp = { XmlTokenType::AttrName,
						             this->currpos,
						             startpos,
						             this->readUntilFirstOf(attrNameEndChars),
							         this->currcontext };
					this->attrnametoken = tmp;
					return tmp;
				}
			}
			else {
				// parsing text
				return { XmlTokenType::Text,
						 this->currpos,
						 startpos,
						 this->readUntilChar('<'),
						 this->currcontext };
			}
		}

		return { XmlTokenType::Undefined,
			     this->currpos,
			     startpos,
			     this->readChars(1),
				 this->currcontext };
	}

	size_t XmlParser::readChars(size_t nchars) {
		if (this->currpos + nchars > this->srcLength) {
			nchars = this->srcLength - this->currpos;
		}
		this->currpos += nchars;
		return nchars;
	}

	size_t XmlParser::readNextWord(bool skipQuotedStrings) {
		if (skipQuotedStrings) {
			const char* cursor = this->srcText + this->currpos;
			size_t num = 0;
			size_t n = this->readChars(1);
			while (n > 0) {
				num += n;
				if (cursor[num] == ' ' || cursor[num] == '\t' || cursor[num] == '\r' || cursor[num] == '\n') {
					break;
				}
				else if (cursor[num] == '"') {
					num += this->readUntil("\"", 1, true);
					break;
				}
				else if (cursor[num] == '\'') {
					num += this->readUntil("'", 1, true);
					break;
				}
				n = this->readChars(1);
			}

			return num;
		}
		else {
			return this->readUntilFirstOf(wordEndChars);
		}
	}

	size_t XmlParser::readUntilChar(char character, size_t offset, bool goAfter) {
		if (offset > 0) offset = this->readChars(offset);
		const char* cursor = this->srcText + this->currpos;
		size_t remaining = this->srcLength - this->currpos;
		const char* found = (const char*)memchr(cursor, character, remaining);
		size_t res = remaining;
		if (found != NULL) {
			res = found - cursor;
			if (goAfter) ++res;
		}
		this->currpos += res;
		return res + offset;
	}

	size_t XmlParser::readUntilFirstOf(const CharSet& characters) {
		const char* start = this->srcText + this->currpos;
		const char* end = this->srcText + this->srcLength;
		const char* cursor = start;
		while (cursor < end && !characters.contains[(unsigned char)*cursor]) ++cursor;
		this->currpos += cursor - start;
		return cursor - start;
	}

	size_t XmlParser::readUntilFirstNotOf(const CharSet& characters) {
		const char* start = this->srcText + this->currpos;
		const char* end = this->srcText + this->srcLength;
		const char* cursor = start;
		while (cursor < end && characters.contains[(unsigned char)*cursor]) ++cursor;
		this->currpos += cursor - start;
		return cursor - start;
	}

	size_t XmlParser::readUntil(const char* delimiter, size_t offset, bool goAfter) {
		if (offset > 0) offset = this->readChars(offset);
		const char* cursor = this->srcText + this->currpos;
		const char* end = this->srcText + this->srcLength;
		const char* found = findDelimiter(cursor, end, delimiter);
		size_t res = end - cursor;	// unterminated segment: read all that remains, but not more
		if (found != NULL) {
			res = found - cursor;
			if (goAfter) res += strlen(delimiter);
		}
		this->currpos += res;
		return res + offset;
	}

	size_t XmlParser::readDeclaration() {
		/*
		* we are starting to parse a declaration like followings
		*    <![INCLUDE
		*    <!DOCTYPE
		*    <!ENTITY
		*    <![%draft;[
		*    etc.
		* based on https://www.w3.org/TR/xml/ analysis, I'll consider three kinds of declarations:
		* 1) <!...  >
		* 2) <!... [
		*    ...
		*    ]>
		* 3) <![ ... [
		*    ...
		*    ]]>
		*/

		size_t res = 0;
		const char* cursor = this->srcText + this->currpos;
		bool continueloop = true;

		if (cursor[2] == '[') {
			res += this->readChars(3);
		}
		else {
			res += this->readChars(2);
		}
		while (continueloop) {
			res += this->readUntilFirstOf(declarationChars);
			cursor = this->srcText + this->currpos;
			if (cursor[0] == '\"') {
				res += this->readUntil("\"", 1, true);
			} else if (cursor[0] == '\'') {
				res += this->readUntil("'", 1, true);
			}
			else {
				res += this->readChars(1);
				continueloop = false;
			}
		}
		return res;
	}

	std::string XmlParser::getTokenName() {
		if (!this->preserveSpace.empty() && this->preserveSpace.top()) {
			switch (this->currtoken->type) {
				case XmlTokenType::TagOpening: return "_TAG_OPENING_";
				case XmlTokenType::TagClosing: return "_TAG_CLOSING_";
				case XmlTokenType::TagOpeningEnd: return "_TAG_OPENING_END_";
				case XmlTokenType::TagClosingEnd: return "_TAG_CLOSING_END_";
				case XmlTokenType::TagSelfClosingEnd: return "_TAG_SELFCLOSING_END_";
				case XmlTokenType::AttrName: return "_ATTR_NAME_";
				case XmlTokenType::AttrValue: return "_ATTR_VALUE_";
				case XmlTokenType::Text: return "_TEXT_";
				case XmlTokenType::Whitespace: return "_WHITESPACE_";
				case XmlTokenType::Instruction: return "_INSTRUCTION_";
				case XmlTokenType::DeclarationBeg: return "_DECLARATION_";
				case XmlTokenType::DeclarationEnd: return "_DECLARATION_END_";
				case XmlTokenType::DeclarationSelfClosing: return "_DECLARATION_SELFCLOSING_";
				case XmlTokenType::Comment: return "_COMMENT_";
				case XmlTokenType::CDATA: return "_CDATA_";
				case XmlTokenType::LineBreak: return "_LINEBREAK_";
				case XmlTokenType::Equal: return "_EQUAL_";
				case XmlTokenType::EndOfFile: return "_EOF_";
				case XmlTokenType::Undefined:
				default: return "_UNDEFINED_";
			}
		}
		else {
			switch (this->currtoken->type) {
				case XmlTokenType::TagOpening: return "TAG_OPENING";
				case XmlTokenType::TagClosing: return "TAG_CLOSING";
				case XmlTokenType::TagOpeningEnd: return "TAG_OPENING_END";
				case XmlTokenType::TagClosingEnd: return "TAG_CLOSING_END";
				case XmlTokenType::TagSelfClosingEnd: return "TAG_SELFCLOSING_END";
				case XmlTokenType::AttrName: return "ATTR_NAME";
				case XmlTokenType::AttrValue: return "ATTR_VALUE";
				case XmlTokenType::Text: return "TEXT";
				case XmlTokenType::Whitespace: return "WHITESPACE";
				case XmlTokenType::Instruction: return "INSTRUCTION";
				case XmlTokenType::DeclarationBeg: return "DECLARATION";
				case XmlTokenType::DeclarationEnd: return "DECLARATION_END";
				case XmlTokenType::Comment: return "COMMENT";
				case XmlTokenType::CDATA: return "CDATA";
				case XmlTokenType::LineBreak: return "LINEBREAK";
				case XmlTokenType::Equal: return "EQUAL";
				case XmlTokenType::EndOfFile: return "EOF";
				case XmlTokenType::Undefined:
				default: return "UNDEFINED";
			}
		}
	}
}