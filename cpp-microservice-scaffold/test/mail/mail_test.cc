
#include "mail.h"

#include <cstdlib>
#include <iostream>
#include <memory>

int main()
{
    const char* user = std::getenv("MAIL_USER");
    const char* pass = std::getenv("MAIL_PASS");
    const char* to = std::getenv("MAIL_TO");

    if (!user || !pass || !to) {
        std::cerr << "Missing mail environment variables\n";
        return 1;
    }

    bitecode::mail_settings settings = {
        user,
        pass,
        "smtps://smtp.163.com:465",
        user
    };

    std::unique_ptr<bitecode::CodeClient> client =
        std::make_unique<bitecode::MailClient>(settings);

    bool result = client->send(to, "6789");

    if (!result) {
        std::cerr << "Mail send failed\n";
        return 1;
    }

    std::cout << "Mail send succeeded\n";
    return 0;
}
