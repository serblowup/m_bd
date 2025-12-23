-- dump.sql - Дамп базы данных магазина одежды
-- Для восстановления: sqlite3 magazine.db < dump.sql

BEGIN TRANSACTION;

PRAGMA foreign_keys = OFF;

-- Удаление существующих таблиц
DROP TABLE IF EXISTS orders;
DROP TABLE IF EXISTS cards;
DROP TABLE IF EXISTS products;
DROP TABLE IF EXISTS categories;
DROP TABLE IF EXISTS users;

-- Создание таблицы пользователей (users)
CREATE TABLE users (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    login VARCHAR(50) NOT NULL UNIQUE,
    password_hash VARCHAR(255) NOT NULL,
    role VARCHAR(20) DEFAULT 'u' CHECK (role IN ('u', 's', 'a', 'o')),
    created_at DATETIME DEFAULT CURRENT_TIMESTAMP
);

-- Создание таблицы категорий (categories)
CREATE TABLE categories (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name VARCHAR(100) NOT NULL UNIQUE
);

-- Создание таблицы товаров (products)
CREATE TABLE products (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    article VARCHAR(50) NOT NULL UNIQUE,
    name VARCHAR(200) NOT NULL,
    brand VARCHAR(100),
    description TEXT,
    price DECIMAL(10, 2) NOT NULL CHECK (price >= 0),
    category_id INTEGER NOT NULL,
    image_url VARCHAR(255),
    total_quantity INTEGER NOT NULL DEFAULT 0 CHECK (total_quantity >= 0),
    created_at DATETIME DEFAULT CURRENT_TIMESTAMP,
    FOREIGN KEY (category_id) REFERENCES categories(id) ON DELETE CASCADE
);

-- Создание таблицы корзин (cards)
CREATE TABLE cards (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id INTEGER NOT NULL,
    product_id INTEGER NOT NULL,
    quantity INTEGER NOT NULL CHECK (quantity > 0),
    added_at DATETIME DEFAULT CURRENT_TIMESTAMP,
    FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE,
    FOREIGN KEY (product_id) REFERENCES products(id) ON DELETE CASCADE
);

-- Создание таблицы заказов (orders)
CREATE TABLE orders (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    cart_id INTEGER NOT NULL,
    user_id INTEGER NOT NULL,
    product_id INTEGER NOT NULL,
    product_name VARCHAR(200) NOT NULL,
    quantity INTEGER NOT NULL CHECK (quantity > 0),
    total_price DECIMAL(10, 2) NOT NULL CHECK (total_price >= 0),
    status VARCHAR(20) DEFAULT 'pending' CHECK (status IN ('pending', 'processing', 'shipped', 'delivered', 'cancelled')),
    created_at DATETIME DEFAULT CURRENT_TIMESTAMP,
    FOREIGN KEY (cart_id) REFERENCES cards(id) ON DELETE CASCADE,
    FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE,
    FOREIGN KEY (product_id) REFERENCES products(id) ON DELETE CASCADE
);

-- Вставка пользователей
INSERT INTO users (login, password_hash, role) VALUES 
('sec', 'sha256:5e884898da28047151d0e56f8dc6292773603d0d6aabbdd62a11ef721d1542d8', 's'),
('admin', 'sha256:5e884898da28047151d0e56f8dc6292773603d0d6aabbdd62a11ef721d1542d8', 'a'),
('oper', 'sha256:5e884898da28047151d0e56f8dc6292773603d0d6aabbdd62a11ef721d1542d8', 'o'),
('ivan', '026e1b267bb99b0f61731c9377320447:ceec5e3c43db4afa01b2e01511e683085903868f7b32c8f1e8bd86817e579bbc', 'u'),
('anna', '026e1b267bb99b0f61731c9377320447:ceec5e3c43db4afa01b2e01511e683085903868f7b32c8f1e8bd86817e579bbc', 'u');

-- Вставка категорий
INSERT INTO categories (name) VALUES 
('Мужская одежда'),
('Женская одежда'),
('Обувь'),
('Футболки'),
('Джинсы'),
('Платья'),
('Кроссовки'),
('Рубашки'),
('Юбки'),
('Куртки');

-- Вставка товаров
INSERT INTO products (article, name, brand, description, price, category_id, total_quantity, image_url) VALUES 
('TS001', 'Футболка черная Nike', 'Nike', 'Хлопок 100%', 1299.99, 4, 50, 'tsh-nike-bl.jpg'),
('TS002', 'Футболка белая Adidas', 'Adidas', 'Спортивная', 1599.99, 4, 40, 'tsh-adi.jpg'),
('TS003', 'Футболка серая Puma', 'Puma', 'Черная', 1799.99, 4, 35, 'tsh-puma.jpg'),
('TS004', 'Футболка с принтом', NULL, 'Хлопок, принт', 899.99, 4, 60, 'default.jpg'),
('JE001', 'Джинсы синие Levis 501', 'Levis', 'Классические', 4999.99, 5, 30, 'levis501.jpg'),
('JE002', 'Джинсы черные Wrangler', 'Wrangler', 'Скинни', 4299.99, 5, 25, 'default.jpg'),
('DR001', 'Платье летнее Zara', 'Zara', 'Летнее', 3999.99, 6, 25, 'default.jpg'),
('DR002', 'Платье вечернее Mango', 'Mango', 'Вечернее', 6999.99, 6, 15, 'default.jpg'),
('SN001', 'Кроссовки Nike Air Max', 'Nike', 'Беговые', 8999.99, 7, 20, 'default.jpg'),
('SN002', 'Кроссовки Adidas Ultraboost', 'Adidas', 'Ультрабуст', 7999.99, 7, 15, 'au.jpg'),
('SN003', 'Кроссовки Puma RS-X', 'Puma', 'Повседневные', 6499.99, 7, 18, 'pumarsx.jpg'),
('SH001', 'Рубашка офисная', 'H&M', 'Хлопок', 2499.99, 8, 40, 'default.jpg'),
('SH002', 'Рубашка в клетку', 'Tommy Hilfiger', 'Фланель', 3299.99, 8, 22, 'default.jpg'),
('SK001', 'Юбка миди', 'Zara', 'Шерсть', 3599.99, 9, 28, 'default.jpg'),
('JK001', 'Куртка зимняя', 'The North Face', 'Пуховик', 12999.99, 10, 12, 'default.jpg'),
('JK002', 'Куртка джинсовая', 'Levis', 'Деним', 5999.99, 10, 20, 'default.jpg');

-- Тестовые данные для корзин (cards)
INSERT INTO cards (user_id, product_id, quantity) VALUES
(4, 1, 2),
(4, 5, 1),
(5, 2, 1),
(5, 10, 1);

-- Тестовые данные для заказов (orders)
INSERT INTO orders (cart_id, user_id, product_id, product_name, quantity, total_price, status) VALUES
(1, 4, 1, 'Футболка черная Nike', 2, 2599.98, 'delivered'),
(2, 4, 5, 'Джинсы синие Levis 501', 1, 4999.99, 'shipped'),
(3, 5, 2, 'Футболка белая Adidas', 1, 1599.99, 'processing'),
(4, 5, 10, 'Кроссовки Adidas Ultraboost', 1, 7999.99, 'pending');

-- Создание индексов
CREATE INDEX idx_products_name ON products(name);
CREATE INDEX idx_products_brand ON products(brand);
CREATE INDEX idx_products_category ON products(category_id);
CREATE INDEX idx_products_article ON products(article);
CREATE INDEX idx_cards_user ON cards(user_id);
CREATE INDEX idx_orders_user ON orders(user_id);
CREATE INDEX idx_orders_cart ON orders(cart_id);

PRAGMA foreign_keys = ON;
COMMIT;
