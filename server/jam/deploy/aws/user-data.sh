#!/bin/bash
# EC2 user data for one Jam node (JAM_OPERATIONS.md, "Production: AWS"). Fill the five
# placeholders per instance; nothing secret goes here (user data is readable through IMDS).
# It fetches setup.sh from the private deploy bucket, checks its SHA-256 and runs it.
set -euo pipefail
export JAM_PUBLIC_IP="@ELASTIC_IP@"
export JAM_REGION_NAME="@REGION_NAME@"
export BUCKET="@DEPLOY_BUCKET@" BUCKET_REGION="@DEPLOY_BUCKET_REGION@"  # your private deploy bucket (JAM_OPERATIONS.md)
export IMAGE_KEY="jam" IMAGE_TAG="unrecorded-jam:0.2.0"
export IMAGE_SHA256="@IMAGE_SHA256@"
SETUP_SHA256="@SETUP_SHA256@"
mkdir -p /opt/unrecorded-jam
aws s3 cp "s3://$BUCKET/setup.sh" /opt/unrecorded-jam/setup.sh --region "$BUCKET_REGION" --only-show-errors
echo "$SETUP_SHA256  /opt/unrecorded-jam/setup.sh" | sha256sum -c --quiet -
bash /opt/unrecorded-jam/setup.sh 2>&1 | tee -a /var/log/unrecorded-jam-setup.log
