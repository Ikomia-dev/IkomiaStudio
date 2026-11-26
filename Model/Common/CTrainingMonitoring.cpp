#include "CTrainingMonitoring.h"
#include "UtilsTools.hpp"
#include <QtNetwork/QNetworkReply>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>

CTrainingMonitoring::CTrainingMonitoring(QNetworkAccessManager *pNetworkMgr)
{
    m_pNetworkMgr = pNetworkMgr;

    m_mlflowConfig["host"] = "0.0.0.0";
    m_mlflowConfig["store_folder"] = Utils::MLflow::getStoreFolder();
    m_mlflowConfig["db_path"] = Utils::MLflow::getDatabasePath();
    m_mlflowConfig["store_uri"] = Utils::MLflow::getBackendStoreURI();
    m_mlflowConfig["artifact_uri"] = Utils::MLflow::getArtifactURI();
    m_mlflowConfig["tracking_uri"] = Utils::MLflow::getTrackingURI();

    m_tensorboardConfig["log_dir"] = Utils::Tensorboard::getLogDirUri();
    m_tensorboardConfig["tracking_uri"] = Utils::Tensorboard::getTrackingURI();
}

void CTrainingMonitoring::setMLflowConfig(const std::string &key, const std::string &value)
{
    m_mlflowConfig[key] = value;
}

void CTrainingMonitoring::setTensorboadConfig(const std::string &key, const std::string &value)
{
    m_tensorboardConfig[key] = value;
}

void CTrainingMonitoring::checkMLflowServer()
{
    assert(m_pNetworkMgr);

    QString trackingUri = QString::fromStdString(m_mlflowConfig.at("tracking_uri"));

    // Create local directory hosting MLflow SQLite database and artifacts
    Utils::File::createDirectory(m_mlflowConfig.at("store_folder"));
    Utils::File::createDirectory(m_mlflowConfig.at("artifact_uri"));

    // Check if server is already running
    QString checkUrl = trackingUri + "/health";
    auto pReply = m_pNetworkMgr->get(QNetworkRequest(QUrl(checkUrl)));

    QEventLoop loop;
    connect(pReply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();

    auto statusCode = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    pReply->deleteLater();

    if(statusCode.toInt() == 200)
    {
        Utils::print(tr("MLflow tracking server is started."), QtInfoMsg);
        return;
    }

    // One-time migration of runs stored with the former MLflow file store backend
    if(!migrateMLflowFileStore())
        return;

    QString host = QString::fromStdString(m_mlflowConfig.at("host"));
    QString storeUri = QString::fromStdString(m_mlflowConfig.at("store_uri"));
    // RFC 8089 file URI: file:///home/... or file:///C:/...
    QString artifactUri = QUrl::fromLocalFile(QDir(QString::fromStdString(m_mlflowConfig.at("artifact_uri"))).absolutePath()).toString();
    int port = QUrl(trackingUri).port(5000);

    QStringList args;
    args << "server";
    args << "--backend-store-uri" << storeUri;
    args << "--default-artifact-root" << artifactUri;
    args << "--host" << host;
    args << "--port" << QString::number(port);

    Utils::print("Starting MLflow server...", QtInfoMsg);

    if (QProcess::startDetached("mlflow", args))
        Utils::print(tr("MLflow server started."), QtInfoMsg);
    else
        Utils::print(tr("Failed to launch MLflow server. Check if mlflow Python package is correctly installed."), QtWarningMsg);
}

bool CTrainingMonitoring::hasMLflowFileStoreData(const QString &storeFolder) const
{
    // Experiments of the former file store backend are numeric folders containing meta.yaml.
    // Artifact folders of the SQLite backend live in the same directory but have no meta.yaml.
    const QStringList folders = {storeFolder, storeFolder + "/.trash"};
    for(const auto& folder : folders)
    {
        QDir dir(folder);
        if(!dir.exists())
            continue;

        const auto entries = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for(const auto& entry : entries)
        {
            bool bNumeric = false;
            entry.fileName().toLongLong(&bNumeric);

            if(bNumeric && QFile::exists(entry.absoluteFilePath() + "/meta.yaml"))
                return true;
        }
    }
    return false;
}

void CTrainingMonitoring::removeMLflowDatabase(const QString &dbPath) const
{
    const QStringList suffixes = {"", "-wal", "-shm", "-journal"};
    for(const auto& suffix : suffixes)
        QFile::remove(dbPath + suffix);
}

bool CTrainingMonitoring::normalizeMLflowFileUris(const QString &dbPath) const
{
    // Rewrite legacy "file:////abs/path" URIs (former Ikomia default on POSIX) as "file:///abs/path":
    // Python 3.14 urllib rejects them, making artifacts unreachable.
    const QString connectionName = "ikomia_mlflow_migration";
    bool bOk = true;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connectionName);
        db.setDatabaseName(dbPath);

        if(!db.open())
            bOk = false;
        else
        {
            const std::vector<std::pair<QString, QString>> columns = {
                {"runs", "artifact_uri"},
                {"experiments", "artifact_location"}
            };
            db.transaction();
            QSqlQuery q(db);

            for(const auto& col : columns)
            {
                QString sql = QString("UPDATE %1 SET %2 = 'file://' || substr(%2, 9) WHERE %2 LIKE 'file:////%'")
                        .arg(col.first, col.second);

                if(!q.exec(sql))
                {
                    Utils::print(q.lastError().text(), QtWarningMsg);
                    bOk = false;
                    break;
                }
            }

            if(bOk)
                bOk = db.commit();
            else
                db.rollback();

            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    return bOk;
}

bool CTrainingMonitoring::migrateMLflowFileStore()
{
    QString storeFolder = QDir(QString::fromStdString(m_mlflowConfig.at("store_folder"))).absolutePath();
    QString dbPath = QDir(QString::fromStdString(m_mlflowConfig.at("db_path"))).absolutePath();
    QString targetUri = QString::fromStdString(m_mlflowConfig.at("store_uri"));

    if(QFile::exists(dbPath) || !hasMLflowFileStoreData(storeFolder))
        return true;

    Utils::print(tr("Migrating MLflow runs from file storage to %1 (one-time operation)...").arg(dbPath), QtInfoMsg);

    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.start("mlflow", {"migrate-filestore", "--source", storeFolder, "--target", targetUri, "--no-progress"});

    QString error;
    if(!proc.waitForStarted())
        error = tr("unable to launch mlflow");
    else
    {
        proc.waitForFinished(-1);
        if(proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
        {
            QStringList lines = QString::fromUtf8(proc.readAllStandardError()).trimmed().split('\n');
            error = lines.isEmpty() || lines.last().isEmpty() ? tr("exit code %1").arg(proc.exitCode()) : lines.last();
        }
        else if(!normalizeMLflowFileUris(dbPath))
            error = tr("unable to update artifact URIs in database");
    }

    if(!error.isEmpty())
    {
        // Remove partial database so that migration is retried on next start
        removeMLflowDatabase(dbPath);
        Utils::print(tr("MLflow runs migration failed (%1). MLflow server is not started to preserve your history, "
                        "training metrics will not be logged. To migrate manually: "
                        "mlflow migrate-filestore --source \"%2\" --target \"%3\"")
                     .arg(error, storeFolder, targetUri), QtWarningMsg);
        return false;
    }

    Utils::print(tr("MLflow runs migration completed successfully."), QtInfoMsg);
    return true;
}

void CTrainingMonitoring::checkTensorboardServer()
{
    assert(m_pNetworkMgr);

    QString logDir = QString::fromStdString(m_tensorboardConfig["log_dir"]);
    QString trackingUri = QString::fromStdString(m_tensorboardConfig["tracking_uri"]);

    // Create local directory to store MLflow experiments and runs
    Utils::File::createDirectory(m_tensorboardConfig["log_dir"]);

    // Check if server is already running
    auto pReply = m_pNetworkMgr->get(QNetworkRequest(QUrl(trackingUri)));
    QEventLoop loop;
    connect(pReply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    auto statusCode = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute);

    if(statusCode.toInt() == 200)
    {
        Utils::print(tr("Tensorboard tracking server is started."), QtInfoMsg);
        return;
    }

    // Launch server
    Utils::print("Starting Tensorboard server...", QtInfoMsg);
    QStringList args;
    QString cmd = "tensorboard";
    args << "--logdir" << logDir;

    auto pProcess = new QProcess(this);
    connect(pProcess, &QProcess::errorOccurred, [&](QProcess::ProcessError error)
    {
        QString msg;
        switch(error)
        {
            case QProcess::FailedToStart:
                msg = tr("Failed to launch Tensorboard server. Check if the process is already running or if tensorboard Python package is correctly installed.");
                break;
            case QProcess::Crashed:
                msg = tr("Tensorboard server crashed.");
                break;
            case QProcess::Timedout:
                msg = tr("Tensorboard server do not respond. Process is waiting...");
                break;
            case QProcess::UnknownError:
                msg = tr("Tensorboard server encountered an unknown error...");
                break;
            default: break;
        }
        Utils::print(msg, QtWarningMsg);
    });
    connect(pProcess, &QProcess::started, [&]
    {
        Utils::print(tr("Tensorboard server started successfully."), QtInfoMsg);
    });
    pProcess->startDetached(cmd, args);
}
