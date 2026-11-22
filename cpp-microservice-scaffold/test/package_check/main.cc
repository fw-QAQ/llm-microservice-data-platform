#include <bite_scaffold/mail.h>

#include <iostream>

int main()
{
    bitecode::mail_settings settings;

    settings.username = "";
    settings.password = "";
    settings.url = "smtp://127.0.0.1:1025";
    settings.from = "test@example.com";

    // 这里只测试对象创建与销毁，不实际发送邮件。
    bitecode::MailClient client(settings);

    std::cout << "bite_scaffold package test passed!\n";

    return 0;
}