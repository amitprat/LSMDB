#pragma once
#include <Header.h>

/*
{
  "name": "users",
  "columns": [
    {
      "name": "id",
      "type": "int",
      "primaryKey": true
    },
    {
      "name": "email",
      "type": "string",
      "primaryKey": false
    },
    {
      "name": "age",
      "type": "int",
      "primaryKey": false
    }
  ]
}
*/

struct ColumnDef
{
    std::string name;
    std::string type; // e.g. "string", "int"
    bool primaryKey = false;
};

struct TableSchema
{
    std::string name;
    std::vector<ColumnDef> columns;

    [[nodiscard]] std::vector<std::string> getPrimaryKeys() const
    {
        std::vector<std::string> pks;
        for (auto &c: columns) if (c.primaryKey) pks.push_back(c.name);
        return pks;
    }

    static TableSchema fromJson(const nlohmann::json &j)
    {
        TableSchema schema;

        if (j.contains("name") && j["name"].is_string()) schema.name = j["name"].get<std::string>();
        else throw std::runtime_error("TableSchema JSON must contain 'name' or provide override name");

        if (!j.contains("columns") || !j["columns"].is_array()) throw std::runtime_error("TableSchema JSON must contain an array 'columns'");

        for (const auto &col: j["columns"])
        {
            ColumnDef c;
            if (!col.contains("name") || !col["name"].is_string()) throw std::runtime_error("Column definition must contain a string 'name'");
            c.name = col["name"].get<std::string>();

            if (col.contains("primaryKey") && col["primaryKey"].is_boolean()) c.primaryKey = col["primaryKey"].get<bool>();

            schema.columns.push_back(c);
        }

        return schema;
    }

    [[nodiscard]] nlohmann::json toJson() const
    {
        nlohmann::json j;
        j["name"] = name;
        j["columns"] = nlohmann::json::array();
        for (const auto &c: columns)
        {
            nlohmann::json jc;
            jc["name"] = c.name;
            jc["primaryKey"] = c.primaryKey;
            j["columns"].push_back(jc);
        }
        return j;
    }
};
