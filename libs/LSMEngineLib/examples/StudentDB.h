#pragma once
#include <Header.h>
#include "database/DatabaseConfiguration.h"
#include "database/DatabaseEngine.h"

class StudentDB
{
public:
    static void run()
    {
        string dataDir = getConfig<string>(ConfigNames::DATA_DIR, string(DEFAULT_DATA_DIR));
        std::filesystem::remove_all(dataDir);
        std::filesystem::create_directories(dataDir);

        cout << format("Data directory: {}", dataDir) << endl;

        // Base configuration for the engine
        const auto engine = std::make_shared<DatabaseEngine>(DatabaseConfiguration{.dataDir = dataDir});

        string dbName = "students";
        cout << format("Creating database: {}", dbName) << endl;
        const auto db = engine->getOrCreateDatabase(dbName);

        BEGIN_SCHEMA(StudentDetails)
            PRIMARY_KEY(id, string)
            PRIMARY_KEY(name, string)
            COLUMN(name, string)
            COLUMN(age, int)
            COLUMN(gender, char)
        END_SCHEMA
        cout << format("Created table: {}", StudentDetails.name) << endl;

        auto table = db->getOrCreateTable(StudentDetails);

        // --- Basic inserts ---
        const json student1 = {
            {"id", "1"},
            {"name", "Amit"},
            {"age", 25},
            {"gender", 'M'}
        };

        const json student2 = {
            {"id", "2"},
            {"name", "Pratap"},
            {"age", 26},
            {"gender", 'M'}
        };

        const json student3 = {
            {"id", "3"},
            {"name", "Singh"},
            {"age", 20},
            {"gender", 'M'}
        };

        cout << format("Inserting data into table: {}", StudentDetails.name) << endl;
        auto status = table->put(student1);
        assert(status == Status::OK);
        status = table->put(student2);
        assert(status == Status::OK);
        status = table->put(student3);
        assert(status == Status::OK);

        // --- Basic point reads ---
        cout << format("Reading data from table: {}", StudentDetails.name) << endl;
        auto student1Read = table->get({{"id", "1"}, {"name", "Amit"}});
        assert(student1Read.ok());
        std::cout << student1Read.value().dump(2) << std::endl;

        auto student2Read = table->get({{"id", "2"}, {"name", "Pratap"}});
        assert(student2Read.ok());
        std::cout << student2Read.value().dump(2) << std::endl;

        auto student3Read = table->get({{"id", "3"}, {"name", "Singh"}});
        assert(student3Read.ok());
        std::cout << student3Read.value().dump(2) << std::endl;

        // --- Update (upsert) existing row ---
        cout << "Updating student 1's age to 30 (upsert)" << endl;
        const json student1Updated = {
            {"id", "1"},
            {"name", "Amit"},
            {"age", 30},
            {"gender", 'M'}
        };
        status = table->put(student1Updated);
        assert(status == Status::OK);
        auto student1UpdatedRead = table->get({{"id", "1"}, {"name", "Amit"}});
        assert(student1UpdatedRead.ok());
        std::cout << student1UpdatedRead.value().dump(2) << std::endl;

        // --- Delete and verify tombstone behavior ---
        cout << format("Deleting data from table: {}", StudentDetails.name) << endl;
        status = table->del({{"id", "2"}, {"name", "Pratap"}});
        assert(status == Status::OK);

        cout << format("Reading data from table after deletion: {}", StudentDetails.name) << endl;
        student2Read = table->get({{"id", "2"}, {"name", "Pratap"}});
        assert(!student2Read.ok());
        student2Read.status() == Status::KEY_NOT_FOUND
            ? cout << "Student 2 not found (as expected after deletion)" << endl
            : cout << "Student 2 found (unexpected after deletion)" << endl;

        // --- Range scan over full key range ---
        cout << format("Scanning data from table (rangeScan): {}", StudentDetails.name) << endl;
        auto students = table->rangeScan(
            {{"id", "1"}, {"name", "Amit"}},
            {{"id", "3"}, {"name", "Singh"}}
        );
        for (auto &student: students) std::cout << student.dump(2) << std::endl;

        // --- Query with predicate (e.g. age <= 20) ---
        cout << format("Querying data from table: {}", StudentDetails.name) << endl;
        Query query{
            .table = StudentDetails.name,
            .columns = {"id", "name"},
            .conditions = {Condition{.field = "age", .op = Operator::LTE, .value = "20"}}
        };
        students = table->query(query);
        for (auto &student: students) std::cout << student.dump(2) << std::endl;

        // --- Bulk insert to exercise an LSM flush/compaction path ---
        cout << "Inserting bulk students to exercise LSM flush/compaction" << endl;
        for (int i = 4; i <= 1000; ++i)
        {
            json s = {
                {"id", std::to_string(i)},
                {"name", std::string("Student_") + std::to_string(i)},
                {"age", 18 + (i % 10)},
                {"gender", (i % 2 == 0) ? 'M' : 'F'}
            };
            auto st = table->put(s);
            assert(st == Status::OK);
        }

        cout << "Range scan after bulk insert (subset)" << endl;
        auto subset = table->rangeScan(
            {{"id", "10"}, {"name", "Student_10"}},
            {{"id", "50"}, {"name", "Student_50"}}
        );
        size_t count = 0;
        for (auto &row: subset)
        {
            if (count++ < 5) std::cout << row.dump(2) << std::endl; // print only the first few
        }
        cout << "Total rows in subset range: " << subset.size() << endl;

        cout << "StudentDB example completed successfully" << endl;
    }
};
