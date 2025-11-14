#pragma once
#include <Header.h>

enum class Operator
{
    EQ, NEQ, GT, LT, GTE, LTE
};

inline Operator stringToOperator(const std::string &opStr)
{
    if (opStr == "==" || opStr == "=") return Operator::EQ;
    if (opStr == "!=") return Operator::NEQ;
    if (opStr == ">") return Operator::GT;
    if (opStr == "<") return Operator::LT;
    if (opStr == ">=") return Operator::GTE;
    if (opStr == "<=") return Operator::LTE;
    throw std::invalid_argument("Unknown operator: " + opStr);
}

inline std::string operatorToString(Operator op)
{
    switch (op)
    {
        case Operator::EQ: return "==";
        case Operator::NEQ: return "!=";
        case Operator::GT: return ">";
        case Operator::LT: return "<";
        case Operator::GTE: return ">=";
        case Operator::LTE: return "<=";
    }
    return "unknown";
}

struct Condition
{
    std::string field;
    Operator op;
    std::string value;
};

struct Query
{
    std::string table;
    std::vector<std::string> columns;
    std::vector<Condition> conditions;

    // Convenience factory to parse a SQL-like string into a Query.
    // Delegates to MiniQueryParser and will throw std::runtime_error
    // (or parser-specific exceptions) on invalid input.
    static Query fromString(const std::string &sql);
};

class IQueryParser
{
public:
    virtual ~IQueryParser() = default;

    [[nodiscard]] virtual Query parse(const std::string &sql) = 0;
};

class MiniQueryParser final : public IQueryParser
{
public:
    Query parse(const std::string &sql) override
    {
        Query q;

        std::regex r(R"(SELECT\s+(.+?)\s+FROM\s+(\w+)\s*(?:WHERE\s+(.+))?;?)", std::regex::icase);
        std::smatch match;
        if (!std::regex_search(sql, match, r)) throw std::runtime_error("Invalid query");

        // columns
        std::string colStr = match[1];
        std::vector<std::string> tokens;
        for (auto &&subrange: std::views::split(colStr, ','))
        {
            q.columns.emplace_back(subrange.begin(), subrange.end());
        }

        // table
        q.table = match[2];

        // where
        if (match[3].matched)
        {
            std::string where = match[3];
            std::regex condR(R"((\w+)\s*(=|<|>|<=|>=|!=)\s*([^\sAND]+))", std::regex::icase);
            for (std::sregex_iterator values(where.begin(), where.end(), condR), end; values != end; ++values)
            {
                auto field = (*values)[1].str();
                auto value = (*values)[3].str();

                // Strip optional single/double quotes around the literal, e.g. 'us' -> us, "us" -> us
                if (!value.empty() &&
                    ((value.front() == '\'' && value.back() == '\'') ||
                     (value.front() == '"' && value.back() == '"')) &&
                    value.size() >= 2)
                {
                    value = value.substr(1, value.size() - 2);
                }

                auto op = stringToOperator((*values)[2]);
                q.conditions.push_back({field, op, value});
            }
        }
        return q;
    }

public:
    static bool evaluateCondition(const nlohmann::json &record, const Condition &cond)
    {
        if (!record.contains(cond.field)) return false; // field missing

        const auto &field = record[cond.field];
        const std::string &expected = cond.value;

        // Try to compare numerically if both look like numbers
        bool isNumeric = false;
        double fieldNum = 0.0;
        double expectedNum = 0.0;

        try
        {
            if (field.is_number())
            {
                fieldNum = field.get<double>();
                expectedNum = std::stod(expected);
                isNumeric = true;
            }
            else if (field.is_string())
            {
                std::string s = field.get<std::string>();

                // Only treat as numeric if both sides are clearly numeric (no sign/decimal/whitespace).
                // Otherwise, keep them as strings so simple string equality/ordering works correctly.
                auto isSimpleDigits = [](const std::string &v) {
                    return !v.empty() && ranges::all_of(v, [](const unsigned char c) { return std::isdigit(c); });
                };

                if (isSimpleDigits(s) && isSimpleDigits(expected))
                {
                    fieldNum = std::stod(s);
                    expectedNum = std::stod(expected);
                    isNumeric = true;
                }
            }
        }
        catch (...)
        {
            isNumeric = false;
        }

        int cmp = 0;
        if (isNumeric)
        {
            if (fieldNum < expectedNum) cmp = -1;
            else if (fieldNum > expectedNum) cmp = 1;
        }
        else
        {
            std::string actualStr;
            if (field.is_string()) actualStr = field.get<std::string>();
            else actualStr = field.dump(); // stringify non-string fields

            cmp = actualStr.compare(expected);
        }

        switch (cond.op)
        {
            case Operator::EQ: return cmp == 0;
            case Operator::NEQ: return cmp != 0;
            case Operator::GT: return cmp > 0;
            case Operator::LT: return cmp < 0;
            case Operator::GTE: return cmp >= 0;
            case Operator::LTE: return cmp <= 0;
        }
        return false;
    }
};

// Inline implementation of Query::fromString now that MiniQueryParser is known.
inline Query Query::fromString(const std::string &sql)
{
    MiniQueryParser parser;
    return parser.parse(sql);
}
