#pragma once
#include <stdexcept>
#include <string>

// Base class for all LSM-related exceptions (optional)
class LSMException : public std::runtime_error
{
public:
    explicit LSMException(const std::string &msg) : std::runtime_error(msg)
    {
    }
};

// Key isn't found in MemTable/SSTable/DB
class KeyNotFound final : public LSMException
{
public:
    explicit KeyNotFound(const std::string &key) : LSMException("Key not found: " + key)
    {
    }
};

// Key isn't found in MemTable/SSTable/DB
class KeyDeletedException final : public LSMException
{
public:
    explicit KeyDeletedException(const std::string &key) : LSMException("Key deleted: " + key)
    {
    }
};

// Internal logic, IO, or unexpected server error
class InternalServerError final : public LSMException
{
public:
    explicit InternalServerError(const std::string &msg) : LSMException("Internal server error: " + msg)
    {
    }
};

class TableAlreadyExists final : public LSMException
{
public:
    explicit TableAlreadyExists(const std::string &tableName) : LSMException("Table already exists: " + tableName)
    {
    }
};

class TableNotFound final : public LSMException
{
public:
    explicit TableNotFound(const std::string &tableName) : LSMException("Table not found: " + tableName)
    {
    }
};

class DatabaseAlreadyExists final : public LSMException
{
public:
    explicit DatabaseAlreadyExists(const std::string &name) : LSMException("Database already exists: " + name)
    {
    }
};

class DatabaseNotFound final : public LSMException
{
public:
    explicit DatabaseNotFound(const std::string &name) : LSMException("Database not found: " + name)
    {
    }
};

#define TRY_IGNORE(exc, expr) try { expr; } catch (const exc&) {}
